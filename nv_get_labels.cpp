/*
 * nv_get_labels.cpp
 *
 * cds.lib map, open cell read-only, read oaText / oaEvalText / oaTextDisplay-family shapes on top block.
 * -v defaults to layout. Help usage line: <exe> -l lib -c cell -v view; optional flags below.
 */

#include <iostream>
#include <oaDesignDB.h>
#include "cdsLibDebug.h"
#include <oaPoint.h>
#include <oaText.h>
#include <oaTextDisplay.h>
#include "globfunction.h"
#include "commonFunctions.h"
#include <getopt.h>
#include <algorithm>
#include <cctype>
#include <cstring>
#include <map>
#include <set>
#include <tuple>

#include <fstream>
#include <iomanip>
#include <memory>
#include <sstream>
#include <streambuf>
#include <string>
#include <vector>

using namespace oa;
using namespace std;

struct TeeBuf : streambuf {
    streambuf *a, *b;
    TeeBuf(streambuf* a_, streambuf* b_) : a(a_), b(b_) {}

    int overflow(int ch) override {
        if (ch == EOF) return !EOF;
        char c = static_cast<char>(ch);
        if (a->sputc(c) == EOF) return EOF;
        if (b->sputc(c) == EOF) return EOF;
        return ch;
    }
    int sync() override {
        return (a->pubsync() == 0 && b->pubsync() == 0) ? 0 : -1;
    }
};

/** Discards writes; used to silence library chatter on cout when -log is off. */
struct NullBuf : streambuf {
    int overflow(int ch) override {
        if (ch == EOF) {
            return !EOF;
        }
        return ch;
    }
    int sync() override { return 0; }
};

static string currentPwdString()
{
    const char* pwd = getenv("PWD");
    if (pwd && *pwd) {
        return string(pwd);
    }
    return string(".");
}

static constexpr size_t kUsageColW = 36;

/** Left column width matches option lines (e.g. "  -layers LAY1,LAY2,..."). */
static void usageLine(const char* leftCol, const string& desc)
{
    string l(leftCol);
    if (l.size() < kUsageColW) {
        l.append(kUsageColW - l.size(), ' ');
    }
    cerr << l << desc << endl;
}

/** Help text: show basename only when argv[0] is a full path. */
static string execNameForUsage(const char* argv0)
{
    if (!argv0 || !*argv0) {
        return "nv_get_labels";
    }
    const char* slash = strrchr(argv0, '/');
    return string(slash ? slash + 1 : argv0);
}

void Usage(const char *argv0)
{
    const string exe = execNameForUsage(argv0);
    cerr << string(80, '-') << endl;
    usageLine("  usage", exe + " -l lib -c cell -v view");
    cerr << string(80, '-') << endl;
    usageLine("  -p path_to_cds.lib", "cds.lib path (default: $PWD/cds.lib)");
    usageLine("  -l lib", "library name (required)");
    usageLine("  -c cell", "cell name (required)");
    usageLine("  -v view", "view name (default: layout)");
    usageLine("  -uniquelist", "return list of unique labels, names only  ( works with -labels / -layers )");
    usageLine("  -unique", "return list of unique labels + layer purpose names ( works with -labels / -layers / -coords)");
    usageLine("  -coords", "append origin x y (ignored in -uniquelist)");
    usageLine("  -labels LBL1,LBL2,...", "keep labels whose text contains any listed substring (comma-separated)");
    usageLine("  -layers LAY1,LAY2,...", "keep labels on any listed layer (comma-separated)");
    usageLine("  -log logfile", "write diagnostics and label rows to logfile");
    usageLine("  -h", "print this help and exit");
    cerr << string(80, '-') << endl;
}

oaDesign* eugOpenDesign(const string& libname, const string& cellname, const string& viewname, oaChar mode)
{
    try {
        oaNativeNS oaNs;
        oaScalarName libNameS(oaNs, libname.c_str());
        oaScalarName cellNameS(oaNs, cellname.c_str());
        oaScalarName viewNameS(oaNs, viewname.c_str());
        return oaDesign::open(libNameS, cellNameS, viewNameS, mode);
    } catch (oaCompatibilityError&) {
        exit(1);
    } catch (oaException& excp) {
        cerr << "ERROR: " << excp.getMsg() << endl;
        exit(1);
    }
}

static string layerNameFromNum(oaTech* tech, oaLayerNum num)
{
    if (!tech || num == 0) {
        return num ? (string("L") + to_string(static_cast<int>(num))) : string("");
    }
    oaIter<oaLayer> it(tech->getLayers());
    while (oaLayer* lay = it.getNext()) {
        if (lay->getNumber() == num) {
            oaString name;
            lay->getName(name);
            return string(static_cast<const char*>(name));
        }
    }
    return string("L") + to_string(static_cast<int>(num));
}

static string purposeNameFromNum(oaTech* tech, oaPurposeNum num)
{
    if (!tech || num == 0) {
        return num ? (string("P") + to_string(static_cast<int>(num))) : string("");
    }
    oaIter<oaPurpose> it(tech->getPurposes());
    while (oaPurpose* p = it.getNext()) {
        if (p->getNumber() == num) {
            oaString name;
            p->getName(name);
            return string(static_cast<const char*>(name));
        }
    }
    return string("P") + to_string(static_cast<int>(num));
}

/** One layout text string from oaText / oaEvalText / oaTextDisplay shapes, with LPP. */
struct CellLabel {
    string text;
    string layerName;
    string purposeName;
    oaLayerNum layerNum;
    oaPurposeNum purposeNum;
    oaInt4 x = 0;
    oaInt4 y = 0;
};

static bool cellLabelLess(const CellLabel& a, const CellLabel& b)
{
    if (a.text != b.text) {
        return a.text < b.text;
    }
    if (a.layerName != b.layerName) {
        return a.layerName < b.layerName;
    }
    if (a.purposeName != b.purposeName) {
        return a.purposeName < b.purposeName;
    }
    if (a.layerNum != b.layerNum) {
        return a.layerNum < b.layerNum;
    }
    if (a.purposeNum != b.purposeNum) {
        return a.purposeNum < b.purposeNum;
    }
    if (a.x != b.x) {
        return a.x < b.x;
    }
    return a.y < b.y;
}

/** Fill txt from oaTextDisplay-family shapes; returns false if not that family or on OA error. */
static bool getTextDisplayString(oaShape* shape, oaString& txt)
{
    const oaType ty = shape->getType();
    if (ty != oacPropDisplayType && ty != oacAttrDisplayType && ty != oacTextOverrideType
        && ty != oacInstPropDisplayType && ty != oacInstAttrDisplayType) {
        return false;
    }
    try {
        if (ty == oacAttrDisplayType) {
            oaNativeNS ns;
            static_cast<oaAttrDisplay*>(shape)->getText(ns, txt);
            return true;
        }
        if (ty == oacInstAttrDisplayType) {
            oaNativeNS ns;
            static_cast<oaInstAttrDisplay*>(shape)->getText(ns, txt);
            return true;
        }
        static_cast<oaTextDisplay*>(shape)->getText(txt);
        return true;
    } catch (const oaException&) {
        return false;
    }
}

static void pushCellLabel(vector<CellLabel>& out, oaTech* tech, const oaString& txt, oaShape* shape,
                          const oaPoint& origin)
{
    const char* p = static_cast<const char*>(txt);
    if (!p || !*p) {
        return;
    }
    oaLayerNum ln = shape->getLayerNum();
    oaPurposeNum pn = shape->getPurposeNum();
    CellLabel row;
    row.text = static_cast<const char*>(txt);
    row.layerName = layerNameFromNum(tech, ln);
    row.purposeName = purposeNameFromNum(tech, pn);
    row.layerNum = ln;
    row.purposeNum = pn;
    row.x = origin.x();
    row.y = origin.y();
    out.push_back(std::move(row));
}

/**
 * Returns text from oaText, oaEvalText, and oaTextDisplay-family shapes on the top block.
 * @param block  top block of the open design (null → empty result)
 * @param tech   design tech for layer/purpose names (may be null → numeric fallback names)
 */
vector<CellLabel> getCellTextLabels(oaBlock* block, oaTech* tech)
{
    vector<CellLabel> out;
    if (!block) {
        return out;
    }
    oaIter<oaShape> it(block->getShapes());
    while (oaShape* shape = it.getNext()) {
        const oaType ty = shape->getType();
        if (ty == oacTextType || ty == oacEvalTextType) {
            auto* t = static_cast<oaText*>(shape);
            oaString txt;
            try {
                t->getText(txt);
            } catch (const oaException&) {
                continue;
            }
            oaPoint origin;
            t->getOrigin(origin);
            pushCellLabel(out, tech, txt, shape, origin);
            continue;
        }
        oaString dispTxt;
        if (getTextDisplayString(shape, dispTxt)) {
            auto* td = static_cast<oaTextDisplay*>(shape);
            oaPoint origin;
            td->getOrigin(origin);
            pushCellLabel(out, tech, dispTxt, shape, origin);
        }
    }
    return out;
}

/** Convenience: labels from an already-open layout design. */
vector<CellLabel> getCellTextLabels(oaDesign* design)
{
    if (!design) {
        return {};
    }
    return getCellTextLabels(design->getTopBlock(), design->getTech());
}

static bool isAllUnsignedDigits(const string& s)
{
    if (s.empty()) {
        return false;
    }
    for (char ch : s) {
        if (!isdigit(static_cast<unsigned char>(ch))) {
            return false;
        }
    }
    return true;
}

/** Layer filter: all-digit spec matches layer number; otherwise exact layer name. */
static bool layerFilterMatches(const string& spec, const CellLabel& lab)
{
    if (isAllUnsignedDigits(spec)) {
        const unsigned long n = stoul(spec);
        return static_cast<unsigned long>(lab.layerNum) == n;
    }
    return lab.layerName == spec;
}

static string trimToken(const string& s)
{
    const char* ws = " \t\r\n";
    const size_t b = s.find_first_not_of(ws);
    if (b == string::npos) {
        return string();
    }
    const size_t e = s.find_last_not_of(ws);
    return s.substr(b, e - b + 1);
}

/** Split on commas; trim tokens; append non-empty parts to dest (supports repeated -labels / -layers). */
static void appendCommaTokens(vector<string>& dest, const string& csv)
{
    istringstream iss(csv);
    string part;
    while (getline(iss, part, ',')) {
        string t = trimToken(part);
        if (!t.empty()) {
            dest.push_back(std::move(t));
        }
    }
}

static void applyLabelFilters(vector<CellLabel>& labels,
                              const vector<string>& labelPatterns,
                              const vector<string>& layerSpecs)
{
    if (!layerSpecs.empty()) {
        vector<CellLabel> next;
        next.reserve(labels.size());
        for (const auto& lab : labels) {
            bool keep = false;
            for (const auto& spec : layerSpecs) {
                if (layerFilterMatches(spec, lab)) {
                    keep = true;
                    break;
                }
            }
            if (keep) {
                next.push_back(lab);
            }
        }
        labels.swap(next);
    }
    if (!labelPatterns.empty()) {
        vector<CellLabel> next;
        next.reserve(labels.size());
        for (const auto& lab : labels) {
            bool keep = false;
            for (const auto& pat : labelPatterns) {
                if (lab.text.find(pat) != string::npos) {
                    keep = true;
                    break;
                }
            }
            if (keep) {
                next.push_back(lab);
            }
        }
        labels.swap(next);
    }
}

int main(int argc, char *argv[])
{
    if (argc <= 1) {
        Usage(argv[0]);
        return 1;
    }

    map<string, string> libPathMap;
    string cdsPath;
    string library;
    string cell;
    string view;
    bool uniqueLabelLayerPurpose = false;
    bool includeCoords = false;
    bool uniqueListMode = false;
    string logPath;
    vector<string> labelPatterns;
    vector<string> layerSpecs;

    for (int ai = 1; ai < argc; ++ai) {
        if (argv[ai] && strcmp(argv[ai], "-unique") == 0) {
            argv[ai] = const_cast<char*>("-u");
        }
        if (argv[ai] && strcmp(argv[ai], "-coords") == 0) {
            argv[ai] = const_cast<char*>("-x");
        }
        // Avoid getopt parsing -labels/-layers as -l (library).
        if (argv[ai] && strcmp(argv[ai], "-labels") == 0) {
            argv[ai] = const_cast<char*>("-T");
        }
        if (argv[ai] && strcmp(argv[ai], "-layers") == 0) {
            argv[ai] = const_cast<char*>("-L");
        }
        if (argv[ai] && strcmp(argv[ai], "-log") == 0) {
            argv[ai] = const_cast<char*>("-g");
        }
        if (argv[ai] && strcmp(argv[ai], "-uniquelist") == 0) {
            argv[ai] = const_cast<char*>("-N");
        }
    }

    while (1) {
        int c = getopt(argc, argv, "p:l:c:v:huxT:L:g:N");

        if (c == -1) {
            break;
        }

        switch (c) {
        case 'h':
            Usage(argv[0]);
            return 0;
        case 'g':
            if (optarg) {
                logPath = optarg;
            }
            break;
        case 'N':
            uniqueListMode = true;
            break;
        case 'u':
            uniqueLabelLayerPurpose = true;
            break;
        case 'x':
            includeCoords = true;
            break;
        case 'T':
            if (optarg) {
                appendCommaTokens(labelPatterns, optarg);
            }
            break;
        case 'L':
            if (optarg) {
                appendCommaTokens(layerSpecs, optarg);
            }
            break;
        case 'p':
            cdsPath = string(optarg);
            break;
        case 'l':
            library = string(optarg);
            break;
        case 'c':
            cell = string(optarg);
            break;
        case 'v':
            view = string(optarg);
            break;
        case '?':
            break;
        default:
            break;
        }
    }

    if (view.empty()) {
        view = "layout";
    }

    if (library.empty() || cell.empty()) {
        cerr << "ERROR: -l library and -c cell are required." << endl;
        Usage(argv[0]);
        return 1;
    }

    const string pwd = currentPwdString();

    ofstream logStream;
    if (!logPath.empty()) {
        logStream.open(logPath, ios::trunc);
        if (!logStream.is_open()) {
            cerr << "ERROR: cannot open log file: " << logPath << endl;
            Usage(argv[0]);
            return 1;
        }
    }

    NullBuf diagNullBuf;
    ostream diagNullStream(&diagNullBuf);
    const bool useLog = !logPath.empty();
    ostream& diag = useLog ? static_cast<ostream&>(logStream) : diagNullStream;

    NullBuf nullCoutBuf;
    streambuf* cout_orig = cout.rdbuf();
    streambuf* cerr_orig = cerr.rdbuf();
    unique_ptr<TeeBuf> cerrTee;
    if (useLog) {
        cerrTee.reset(new TeeBuf(cerr_orig, logStream.rdbuf()));
        cerr.rdbuf(cerrTee.get());
        cout.rdbuf(logStream.rdbuf());
    } else {
        cout.rdbuf(&nullCoutBuf);
    }

    oaDesignInit();

    if (cdsPath.empty()) {
        cdsPath = pwd + "/cds.lib";
    }

    diag << "-I- library: " << library << endl;
    diag << "-I- cell: " << cell << endl;
    diag << "-I- view: " << view << endl;
    if (useLog) {
        diag << "-I- log file: " << logPath << endl;
    }
    diag << "-I- using cdsPath: " << cdsPath << endl;
    if (uniqueListMode) {
        diag << "-I- uniquelist: distinct label texts, space-separated on stdout (first occurrence per text)" << endl;
    }
    if (uniqueLabelLayerPurpose && !uniqueListMode) {
        diag << "-I- unique: dedupe by text+layer+purpose (first occurrence kept)" << endl;
    }
    if (includeCoords && !uniqueListMode) {
        diag << "-I- coords: origin x y as microns, 3 decimal places (DBU / DBUPerUU)" << endl;
    } else if (includeCoords && uniqueListMode) {
        diag << "-I- coords: ignored with -uniquelist" << endl;
    }
    if (!layerSpecs.empty()) {
        diag << "-I- layers filter (OR any of " << layerSpecs.size() << "): ";
        for (size_t i = 0; i < layerSpecs.size(); ++i) {
            if (i) {
                diag << ',';
            }
            diag << layerSpecs[i];
        }
        diag << endl;
    }
    if (!labelPatterns.empty()) {
        diag << "-I- labels filter (OR any of " << labelPatterns.size() << " substrings): ";
        for (size_t i = 0; i < labelPatterns.size(); ++i) {
            if (i) {
                diag << ',';
            }
            diag << labelPatterns[i];
        }
        diag << endl;
    }

    initOpenLibsList(cdsPath, libPathMap, const_cast<char*>(""));

    oaDesign* design = eugOpenDesign(library, cell, view, 'r');
    oaBlock* block = design->getTopBlock();

    diag << "design opened in lib:" << library << " cell: " << cell << endl;

    if (!block) {
        cerr << "ERROR: no top block" << endl;
        design->close();
        cout.rdbuf(cout_orig);
        cerr.rdbuf(cerr_orig);
        return 1;
    }

    const oaUInt4 dbuPerUU = block->getDBUPerUU();
    if (includeCoords && !uniqueListMode) {
        diag << "-I- DBUPerUU: " << dbuPerUU << endl;
        if (dbuPerUU == 0) {
            cerr << "-W- getDBUPerUU() is 0; coord columns are raw DBU, not microns" << endl;
            diag << "-W- getDBUPerUU() is 0; coord columns are raw DBU" << endl;
        }
    }

    vector<CellLabel> labels = getCellTextLabels(design);
    applyLabelFilters(labels, labelPatterns, layerSpecs);
    if (uniqueListMode) {
        set<string> seenText;
        vector<CellLabel> uniqueLabels;
        uniqueLabels.reserve(labels.size());
        for (const auto& lab : labels) {
            if (seenText.insert(lab.text).second) {
                uniqueLabels.push_back(lab);
            }
        }
        labels = std::move(uniqueLabels);
    } else if (uniqueLabelLayerPurpose) {
        set<tuple<string, oaLayerNum, oaPurposeNum>> seen;
        vector<CellLabel> uniqueLabels;
        uniqueLabels.reserve(labels.size());
        for (const auto& lab : labels) {
            if (seen.emplace(lab.text, lab.layerNum, lab.purposeNum).second) {
                uniqueLabels.push_back(lab);
            }
        }
        labels = std::move(uniqueLabels);
    }
    sort(labels.begin(), labels.end(), cellLabelLess);
    diag << "-I- label_count: " << labels.size() << endl;

    auto emitLabelRow = [&](ostream& os, const CellLabel& lab) {
        os << lab.text << ' ' << lab.layerName << ' ' << lab.purposeName;
        if (includeCoords) {
            if (dbuPerUU == 0) {
                os << ' ' << lab.x << ' ' << lab.y;
            } else {
                const double xu = static_cast<double>(lab.x) / static_cast<double>(dbuPerUU);
                const double yu = static_cast<double>(lab.y) / static_cast<double>(dbuPerUU);
                ostringstream coord;
                coord << fixed << setprecision(3) << xu << ' ' << yu;
                os << ' ' << coord.str();
            }
        }
        os << endl;
    };

    auto emitListLine = [&](ostream& os) {
        for (size_t i = 0; i < labels.size(); ++i) {
            if (i) {
                os << ' ';
            }
            os << labels[i].text;
        }
        os << endl;
    };

    cout.rdbuf(cout_orig);
    if (uniqueListMode) {
        emitListLine(cout);
        emitListLine(diag);
    } else {
        for (const auto& lab : labels) {
            emitLabelRow(cout, lab);
            emitLabelRow(diag, lab);
        }
    }

    design->close();

    if (useLog) {
        diag << "Finished..." << endl;
    }

    cerr.rdbuf(cerr_orig);

    return 0;
}
