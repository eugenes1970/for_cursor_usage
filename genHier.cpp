/**
 * genHier.cpp
 *
 * OA-native replacement for genHier.il (SKILL).
 * Walks the schematic hierarchy of a top-level design and prints one line
 * per instance reference:
 *
 *   <parentLib> <parentCell> <parentView> <instLib> <instCell> <instView>
 *
 * This matches the output format of genHier.il so the existing parsers
 * (alib_mapping_tool, schematicMigration) can consume it unchanged.
 *
 * Usage:
 *   genHier -l <libName> -c <cellName> [-v <viewName>] [-d <cds.lib>] [-o <outFile>]
 *
 * Defaults: viewName = schematic, cds.lib = ./cds.lib, output = stdout.
 *
 * Build (from the cpp/ directory):
 *   make -f Makefile_genHier genHier
 */

#include <iostream>
#include <fstream>
#include <string>
#include <map>
#include <set>
#include <vector>
#include <cstring>
#include <cstdlib>
#include <unistd.h>
#include <sys/param.h>
#include <wordexp.h>
#include "oaDesignDB.h"

using namespace std;
using namespace oa;

// -----------------------------------------------------------------------
// cds.lib parsing  (self-contained, no dependency on cdsLibDebug.cpp)
// -----------------------------------------------------------------------

static string evalEnv(const string &s) {
    if (s.find('$') == string::npos) return s;
    wordexp_t p;
    if (wordexp(s.c_str(), &p, 0) != 0) return s;
    string result;
    for (size_t i = 0; i < p.we_wordc; i++) result = p.we_wordv[i];
    wordfree(&p);
    return result;
}

static string resolvePath(const string &raw) {
    if (raw.empty()) return raw;
    string s = raw;
    // $(FOO) style → replace whole thing
    if (s.substr(0, 2) == "$(") {
        size_t p1 = s.find('('), p2 = s.find(')');
        if (p1 != string::npos && p2 != string::npos) {
            string var = "$" + s.substr(p1 + 1, p2 - p1 - 1);
            s = evalEnv(var) + s.substr(p2 + 1);
        }
    } else if (s[0] == '$') {
        size_t sl = s.find('/');
        string var = (sl != string::npos) ? s.substr(0, sl) : s;
        string rest = (sl != string::npos) ? s.substr(sl) : "";
        s = evalEnv(var) + rest;
    }
    return s;
}

static string makeAbsolute(const string &path, const string &cdsLibDir) {
    string resolved = resolvePath(path);
    if (!resolved.empty() && resolved[0] == '/') return resolved;
    return cdsLibDir + "/" + resolved;
}

static string dirOf(const string &filepath) {
    size_t pos = filepath.find_last_of('/');
    return (pos != string::npos) ? filepath.substr(0, pos) : ".";
}

static void parseCdsLib(const string &cdslib, map<string, string> &libs, set<string> &seen) {
    if (seen.count(cdslib)) return;
    seen.insert(cdslib);
    ifstream in(cdslib.c_str());
    if (!in) return;
    string line;
    string cdsDir = dirOf(cdslib);
    while (getline(in, line)) {
        if (line.empty() || line[0] == '#' || line[0] == '-') continue;

        // tokenise on whitespace
        vector<string> tok;
        {
            istringstream iss(line);
            string t;
            while (iss >> t) tok.push_back(t);
        }
        if (tok.empty()) continue;

        if ((tok[0] == "INCLUDE" || tok[0] == "SOFTINCLUDE") && tok.size() >= 2) {
            string inc = makeAbsolute(tok[1], cdsDir);
            parseCdsLib(inc, libs, seen);
        } else if ((tok[0] == "DEFINE" || tok[0] == "SOFTDEFINE") && tok.size() >= 3) {
            libs[tok[1]] = makeAbsolute(tok[2], cdsDir);
        } else if (tok[0] == "UNDEFINE" && tok.size() >= 2) {
            libs.erase(tok[1]);
        }
    }
}

static void openAllLibs(const string &cdslib) {
    map<string, string> libs;
    set<string> seen;
    parseCdsLib(cdslib, libs, seen);

    oaDesignInit();
    oaNativeNS ns;
    for (auto &kv : libs) {
        oaScalarName libName(ns, kv.first.c_str());
        if (oaLib::exists(kv.second.c_str()) && !oaLib::find(libName)) {
            try {
                oaLib::open(libName, kv.second.c_str());
            } catch (oaException &e) {
                cerr << "-W- Cannot open lib " << kv.first << ": " << e.getMsg() << endl;
            }
        }
    }
}

// -----------------------------------------------------------------------
// Hierarchy walk
// -----------------------------------------------------------------------

struct HierEntry {
    string parentLib, parentCell, parentView;
    string instLib, instCell, instView;
};

static oaDesign *tryOpen(const string &lib, const string &cell, const string &view) {
    oaNativeNS ns;
    oaScalarName libN(ns, lib.c_str());
    oaScalarName cellN(ns, cell.c_str());

    // Try requested view, then cmos_sch, then symbol
    const char *views[] = { view.c_str(), "cmos_sch", "symbol", nullptr };
    for (int i = 0; views[i]; i++) {
        oaScalarName viewN(ns, views[i]);
        if (oaDesign::exists(libN, cellN, viewN)) {
            try {
                return oaDesign::open(libN, cellN, viewN, 'r');
            } catch (oaException &) {}
        }
    }
    return nullptr;
}

static void walkHier(oaDesign *design, set<oaDesign *> &visited,
                     vector<HierEntry> &result) {
    if (!design || visited.count(design)) return;
    visited.insert(design);

    oaNativeNS ns;
    oaString parentLib, parentCell, parentView;
    {
        oaScalarName n;
        design->getLibName(n); n.get(parentLib);
        design->getCellName(n); n.get(parentCell);
        design->getViewName(n); n.get(parentView);
    }

    // Skip cells with '#' in the name (auto-generated)
    if (strchr(string(parentCell).c_str(), '#')) return;

    oaBlock *blk = design->getTopBlock();
    if (!blk || !blk->isValid()) return;

    // Collect unique inst-header entries (dedup same lib/cell/view)
    set<string> seenInst;
    oaIter<oaInstHeader> hdrIter(blk->getInstHeaders());
    while (oaInstHeader *hdr = hdrIter.getNext()) {
        oaString iLib, iCell, iView;
        hdr->getLibName(ns, iLib);
        hdr->getCellName(ns, iCell);
        hdr->getViewName(ns, iView);

        string key = string(iLib) + " " + string(iCell) + " " + string(iView);
        if (seenInst.count(key)) continue;
        seenInst.insert(key);

        HierEntry e;
        e.parentLib  = string(parentLib);
        e.parentCell = string(parentCell);
        e.parentView = string(parentView);
        e.instLib    = string(iLib);
        e.instCell   = string(iCell);
        e.instView   = string(iView);
        result.push_back(e);

        // Normalise view for recursive open (symbol→schematic)
        string openView = string(iView);
        if (openView == "symbol") openView = "schematic";
        if (openView == "abstract") openView = "layout";

        oaDesign *child = tryOpen(string(iLib), string(iCell), openView);
        if (child) {
            walkHier(child, visited, result);
        }
    }
}

// -----------------------------------------------------------------------
// main
// -----------------------------------------------------------------------

static void usage(const char *prog) {
    cerr << "Usage: " << prog
         << " -l <libName> -c <cellName> [-v <viewName>] [-d <cds.lib>] [-o <outFile>]"
         << endl;
    exit(1);
}

int main(int argc, char *argv[]) {
    string libName, cellName, viewName = "schematic";
    string cdsLibPath, outPath;

    int c;
    while ((c = getopt(argc, argv, "l:c:v:d:o:")) != -1) {
        switch (c) {
            case 'l': libName    = optarg; break;
            case 'c': cellName   = optarg; break;
            case 'v': viewName   = optarg; break;
            case 'd': cdsLibPath = optarg; break;
            case 'o': outPath    = optarg; break;
            default:  usage(argv[0]);
        }
    }

    if (libName.empty() || cellName.empty()) {
        cerr << "-E- -l and -c are required." << endl;
        usage(argv[0]);
    }

    // Resolve cds.lib
    if (cdsLibPath.empty()) {
        char cwd[MAXPATHLEN];
        getcwd(cwd, MAXPATHLEN);
        cdsLibPath = string(cwd) + "/cds.lib";
    }
    {
        ifstream test(cdsLibPath.c_str());
        if (!test) {
            cerr << "-E- " << cdsLibPath << " not found." << endl;
            return 1;
        }
    }

    // Open all OA libraries
    try {
        openAllLibs(cdsLibPath);
    } catch (oaException &e) {
        cerr << "-E- OA init error: " << e.getMsg() << endl;
        return 1;
    }

    // Open top design and walk
    oaDesign *top = tryOpen(libName, cellName, viewName);
    if (!top) {
        cerr << "-E- Cannot open " << libName << " / " << cellName
             << " / " << viewName << endl;
        return 1;
    }

    set<oaDesign *> visited;
    vector<HierEntry> result;
    walkHier(top, visited, result);

    // Output
    ostream *out = &cout;
    ofstream fout;
    if (!outPath.empty()) {
        fout.open(outPath.c_str());
        if (!fout) {
            cerr << "-E- Cannot write to " << outPath << endl;
            return 1;
        }
        out = &fout;
    }

    for (auto &e : result) {
        *out << e.parentLib  << " " << e.parentCell  << " " << e.parentView
             << " " << e.instLib << " " << e.instCell << " " << e.instView
             << "\n";
    }

    // Cleanup
    for (auto *d : visited) {
        if (d) d->close();
    }
    oaIter<oaLib> libIter(oaLib::getOpenLibs());
    while (oaLib *lib = libIter.getNext()) {
        lib->close();
    }

    return 0;
}
