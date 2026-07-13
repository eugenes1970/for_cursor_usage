#include "oaDesign.h"
#include "globfunction.h"
#include "cdsLibDebug.h"

#include "MHoaCpp11Enhancements.h"
#include <unistd.h>
#include <sys/stat.h>

#include <iostream>
#include <map>
#include <string>
#include <fstream>

using std::cout;
using std::cerr;
using std::endl;
using std::map;
using std::string;
using std::ifstream;
using std::ostream;

#define PRINT_EXCEPTION(expr) \
    try { \
        expr \
    } catch (oaException& e) { \
        cout << e.getMsg() << endl; \
    }

using namespace oa;

namespace {

void createRTLlib(const string&, const map<string, string>&);

const oaNativeNS oaNS;
constexpr const char* USAGE = "MHprepareForSnercGUIRun [-l cdsLibPath] libOutputPath";
// XXX make sure env variable exists
const string WSAREA = string(getenv("WSAREA"));

};

int main(int argc, char** argv) {
    enum {
        PARAM_RTLBLOCKSPATH = 0,
        PARAM_NUM,
    };
    string cdsLibPath = string(getenv("WSAREA")) + "/cds.lib";
    int opt;
    while ((opt = getopt(argc, argv, "l:")) != -1) {
        switch (opt) {
            case 'l':   cdsLibPath = optarg;
            default:    cerr << "Usage: " << USAGE << endl; exit(1);
        }
    }
    argv += optind;
    argc -= optind;
    if (argc != PARAM_NUM) {
        cerr << "Usage: " << USAGE << endl;
        exit(1);
    }

    string newRtlBlocksPath = argv[PARAM_RTLBLOCKSPATH];
    map<string, string> libMap;
    initOpenLibsList(cdsLibPath, libMap, "");
    createRTLlib(newRtlBlocksPath, libMap);
    return 0;
}

namespace {

// scalarize all terms (and their nets), and for each output bit create inverter to connect the term to power and ground
void recreateCell(oaDesign* des) {
    oaBlock* top = des->getTopBlock();
    
    oaDesign* invMaster = oaDesign::open(
            oaScalarName(oaNS, "stdcells_08"),
            oaScalarName(oaNS, "invd1_lvt"),
            oaScalarName(oaNS, "symbol"),
            'r'
            );
    assert(invMaster != nullptr);

    for (auto term : top->getTerms()) {
        term->scalarize();
        term->getNet()->scalarize();
    }
    for (auto term : top->getTerms()) {
        if (term->getTermType() != oacOutputTermType) {
            continue;
        }
        oaName termName;
        term->getName(termName);
        oaInst* inst;
        switch (termName.getType()) {
            case oacScalarNameType:
                inst = oaScalarInst::create(top, invMaster, *termName.getScalar(), { 0, 0 });
                break;
            case oacVectorBitNameType: 
                {
                    oaVectorBitName& termVecName = *termName.getVectorBit();
                    oaScalarName baseName;
                    termVecName.getBaseName(baseName);
                    oaUInt4 index = termVecName.getIndex();
                    inst = oaVectorInstBit::create(top, invMaster, baseName, index, { 0, 0 });
                    break;
                }
            default:
                // shouldn't happen
                assert(false);
        }
        oaInstTerm::create(term->getNet(), inst, oaScalarName(oaNS, "in"));
        oaInstTerm::create(term->getNet(), inst, oaScalarName(oaNS, "out"));
    }
}

void createRTLlib(const string& newRtlBlocksPath, const map<string, string>& libMap) {
    constexpr char* rtlBlocksLibName = "rtl_blocks";
    oaLib* rtlBlocksLib = oaLib::find(
            oaScalarName(oaNS, rtlBlocksLibName)
            );
    if (!rtlBlocksLib) {
        return;
    }
    // this lib shouldn't appear on the user's path, so it's necessary (and safe) to 'open' rather than 'find'
    oaScalarName libName(oaNS, (string(rtlBlocksLibName) + "_mhsnercgui").c_str());
    oaLib* rtlBlocksLibNew = oaLib::open(
            libName,
            oaString(newRtlBlocksPath.c_str())
            );
    assert(rtlBlocksLibNew);
    rtlBlocksLib->getAccess(oacReadLibAccess);

    for (auto cell : rtlBlocksLib->getCells()) {
        oaString cellName;
        cell->getName(oaNS, cellName);
        oaDesign* des = spOpenDesign(rtlBlocksLibName, string(cellName), "schematic", 'r');
        if (des != nullptr) {
            recreateCell(des);
            des->saveAs(libName, oaScalarName(oaNS, cellName), oaScalarName(oaNS, "schematic"));
        }
    }
}

};
