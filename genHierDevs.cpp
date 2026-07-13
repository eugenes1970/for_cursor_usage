/**
 * genHierDevs.cpp
 *
 * OA-native extractor of per-instance CDF parameters used by the
 * Device Mapping Helper.
 *
 * Walks the schematic hierarchy of a top-level design and, for every
 * primitive transistor / device instance, prints one line:
 *
 *   <pLib> <pCell> <pView> <iLib> <iCell> <iView> | k1=v1 | k2=v2 | ...
 *
 * Properties printed include any oaProp on the instance (string / int /
 * double) AND any oaParam on the instance for PCells. The Python side
 * decides which properties matter for which migration pair.
 *
 * Usage:
 *   genHierDevs -l <libName> -c <cellName> [-v <viewName>]
 *               [-d <cds.lib>] [-o <outFile>]
 *
 * Defaults: viewName = schematic, cds.lib = ./cds.lib, output = stdout.
 *
 * Build (from the cpp/ directory):
 *   make -f Makefile_genHierDevs genHierDevs
 */

#include <iostream>
#include <fstream>
#include <sstream>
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
// cds.lib parsing  (mirrors genHier.cpp)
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
// Property / parameter extraction for a single instance
// -----------------------------------------------------------------------

// Escape '|' (delimiter) and '\n' inside a value so the line stays parseable.
static string sanitize(const string &s) {
    string out;
    out.reserve(s.size());
    for (char c : s) {
        if (c == '|') out += "\\|";
        else if (c == '\n' || c == '\r') out += ' ';
        else out += c;
    }
    return out;
}

static string oaParamTypeToString(const oaParam &p) {
    ostringstream os;
    switch (p.getType()) {
        case oacIntParamType:    os << p.getIntVal(); break;
        case oacFloatParamType:  os << p.getFloatVal(); break;
        case oacDoubleParamType: os << p.getDoubleVal(); break;
        case oacStringParamType: {
            oaString v; p.getStringVal(v);
            os << string(v);
            break;
        }
        case oacBooleanParamType:
            os << (p.getBooleanVal() ? "true" : "false");
            break;
        case oacTimeParamType:   os << p.getTimeVal(); break;
        // oacAppParamType uses an opaque byte buffer signature; not useful here.
        default: break;
    }
    return os.str();
}

static string oaPropTypeToString(oaProp *p) {
    ostringstream os;
    switch (p->getType()) {
        case oacStringPropType:
        case oacAppPropType: {
            oaString v;
            p->getValue(v);
            os << string(v);
            break;
        }
        case oacIntPropType:
            os << ((oaIntProp *)p)->getValue();
            break;
        case oacFloatPropType:
            os << ((oaFloatProp *)p)->getValue();
            break;
        case oacDoublePropType:
            os << ((oaDoubleProp *)p)->getValue();
            break;
        case oacBooleanPropType:
            os << (((oaBooleanProp *)p)->getValue() ? "true" : "false");
            break;
        case oacTimePropType:
            os << ((oaTimeProp *)p)->getValue();
            break;
        default: {
            // Fall back to generic getValue for anything else
            oaString v;
            try { p->getValue(v); os << string(v); } catch (...) {}
        }
    }
    return os.str();
}

static void collectInstParams(oaInst *inst, map<string, string> &out) {
    // 1) PCell parameters (the typical place CDF values live)
    try {
        oaParamArray parr;
        inst->getParams(parr);
        for (oaUInt4 i = 0; i < parr.getNumElements(); i++) {
            const oaParam &p = parr[i];
            oaString nm; p.getName(nm);
            string key(nm);
            string val = oaParamTypeToString(p);
            if (!key.empty()) out[key] = val;
        }
    } catch (...) {}

    // 2) Direct properties on the instance (less common but possible)
    try {
        oaIter<oaProp> propIter(inst->getProps());
        while (oaProp *p = propIter.getNext()) {
            oaString nm; p->getName(nm);
            string key(nm);
            if (key.empty()) continue;
            // Don't overwrite a PCell param value with a generic property.
            if (out.find(key) == out.end()) {
                out[key] = oaPropTypeToString(p);
            }
        }
    } catch (...) {}
}

// -----------------------------------------------------------------------
// Hierarchy walk
// -----------------------------------------------------------------------

struct DevEntry {
    string parentLib, parentCell, parentView;
    string instLib, instCell, instView;
    map<string, string> params;   // sorted by key for deterministic output
};

static oaDesign *tryOpen(const string &lib, const string &cell, const string &view) {
    oaNativeNS ns;
    oaScalarName libN(ns, lib.c_str());
    oaScalarName cellN(ns, cell.c_str());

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

// Build a dedup key that reflects the *kind* of device instance, not its name.
// Two instances are considered the same device flavor if they share lib/cell/view
// AND the values of every parameter we extracted.
static string dedupKey(const DevEntry &e) {
    ostringstream os;
    os << e.instLib << "/" << e.instCell << "/" << e.instView;
    for (auto &kv : e.params) os << "|" << kv.first << "=" << kv.second;
    return os.str();
}

static void walkHier(oaDesign *design,
                     set<oaDesign *> &visited,
                     vector<DevEntry> &result,
                     set<string> &dedup) {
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

    if (strchr(string(parentCell).c_str(), '#')) return;

    oaBlock *blk = design->getTopBlock();
    if (!blk || !blk->isValid()) return;

    // Iterate every instance (so we can read per-instance params).
    oaIter<oaInst> instIter(blk->getInsts());
    while (oaInst *inst = instIter.getNext()) {
        oaString iLib, iCell, iView;
        inst->getLibName(ns, iLib);
        inst->getCellName(ns, iCell);
        inst->getViewName(ns, iView);

        DevEntry e;
        e.parentLib  = string(parentLib);
        e.parentCell = string(parentCell);
        e.parentView = string(parentView);
        e.instLib    = string(iLib);
        e.instCell   = string(iCell);
        e.instView   = string(iView);

        collectInstParams(inst, e.params);

        string key = dedupKey(e);
        if (!dedup.count(key)) {
            dedup.insert(key);
            result.push_back(e);
        }
    }

    // Recurse via inst-headers (one open per unique master, like genHier).
    set<string> seenMaster;
    oaIter<oaInstHeader> hdrIter(blk->getInstHeaders());
    while (oaInstHeader *hdr = hdrIter.getNext()) {
        oaString iLib, iCell, iView;
        hdr->getLibName(ns, iLib);
        hdr->getCellName(ns, iCell);
        hdr->getViewName(ns, iView);

        string key = string(iLib) + "/" + string(iCell) + "/" + string(iView);
        if (seenMaster.count(key)) continue;
        seenMaster.insert(key);

        string openView = string(iView);
        if (openView == "symbol")   openView = "schematic";
        if (openView == "abstract") openView = "layout";

        oaDesign *child = tryOpen(string(iLib), string(iCell), openView);
        if (child) walkHier(child, visited, result, dedup);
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

    try {
        openAllLibs(cdsLibPath);
    } catch (oaException &e) {
        cerr << "-E- OA init error: " << e.getMsg() << endl;
        return 1;
    }

    oaDesign *top = tryOpen(libName, cellName, viewName);
    if (!top) {
        cerr << "-E- Cannot open " << libName << " / " << cellName
             << " / " << viewName << endl;
        return 1;
    }

    set<oaDesign *> visited;
    vector<DevEntry> result;
    set<string> dedup;
    walkHier(top, visited, result, dedup);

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
             << " " << e.instLib << " " << e.instCell << " " << e.instView;
        for (auto &kv : e.params) {
            *out << " | " << sanitize(kv.first) << "=" << sanitize(kv.second);
        }
        *out << "\n";
    }

    for (auto *d : visited) {
        if (d) d->close();
    }
    oaIter<oaLib> libIter(oaLib::getOpenLibs());
    while (oaLib *lib = libIter.getNext()) {
        lib->close();
    }

    return 0;
}
