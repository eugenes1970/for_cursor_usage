#include "cdsLibDebug.h"
#include "oaDesignDB.h"
//#include "../common/commonTechObserver.h"
//#include "../common/commonLibDefListObserver.h"
//#include "../common/commonFunctions.h"
#include "MHoaCpp11Enhancements.h"

#include <sys/stat.h>

#include <boost/property_tree/ptree.hpp>
#include <boost/property_tree/json_parser.hpp>

#include <sysexits.h>
#include <unistd.h>
#include <stdlib.h>
#include <fnmatch.h>

#include <map>
#include <unordered_map>
#include <regex>
#include <set>
#include <string>

#include <iostream>
#include <sstream>

using std::map;
using std::set;
using std::string;
using std::unordered_map;
using std::vector;

using std::cout;
using std::endl;
using std::cerr;
using std::stringstream;

using std::cmatch;
using std::regex;

// Using-directive because everything in the namespace starts with oa anyway...
using namespace oa;

static void getCellsInDesign(oaDesign* des, map<string, const oaDesign*>* cellsInDes);
static map<string, string> buildCsetMap(const map<string, const oaDesign*>& cells, const string& top);
static map<string, string> getAllTerms(const oaDesign* des);
static bool isCellPassGateStructure(const oaBlock* block);
static void addProcessCsets(map<string, string>* csetMap, const oaDesign* des, const string& cellName);
static void decideChecksToRun(map<string, string>* csetMap, const oaDesign* design, unsigned driveSupplyMinDepth);
static void addMuxCsets(map<string, string>* csetMap, const map<string, const oaDesign*>& cellsInDes);
static void addVregCsets(map<string, string>* csetMap, const map<string, const oaDesign*>& cellsInDes);
static void createSkipCells(string, const map<string, const oaDesign*>& cellsInDes);
static void outputCsetFile(const map<string, string>& csets, bool forSnercRun, bool oaDir, bool outputCsetAppend);
static void outputCSVFile(const map<string, string>& csets);

static vector<string> split(const string& str, char delim);
static bool verifyEnvironment();
 
static const char* nseRoot;
static const char* goCsetSite;
static const char* goCsetProjectSite;

static const char* usage = 
    "-I- Usage: MHgetCsetsFromCell [OPTIONS] libName cellName viewName cdsLibPath\n"
    "  -c: output in csv format (mutualy exclusive with -s)\n"
    "  -s: add csets for running snercGUI (mutualy exclusive with -c)\n"
    "  -d: set schFormat to OA_DIRECT (ignored when -s is not specified)\n"
    "  -f <fileName>: output result to <fileName> instead of stdout\n"
    "  -a: output csets as append (cset +<name>). Ignored when output format is csv\n"
    "  -m: output mux csets (if a cell contains only pass-gates, it is added to netercMuxes)\n"
    "  -v: output vreg csets\n"
    "  -u <depth>: output csets to exclude drive supply on cells of depth < [depth]\n"
    ;


void repError(std::ostream& os, const char* msg) {
  os << "-E-(MHgetCsetsFromCell) " << msg << '\n';
}

void repError(std::ostream& os, const string& msg) {
  repError(cerr, msg.c_str());
}

int main(int argc, char** argv) {
    if (!verifyEnvironment()) {
        return EX_USAGE;
    }
    
    cout << "#";
    for (int i = 0; i < argc; ++i) {
        cout << ' ' << argv[i];
    }
    cout << '\n';
    
    bool outputForSnerc = false;
    bool outputOaDirect = false;
    bool outputCSV = false;
    bool outputAppend = false;
    bool outputMuxes = false;
    bool outputVregs = false;
    int driveSupplyMinLevel = 0;
    string outFileName;

    int opt;
    while ((opt = getopt(argc, argv, "sdcamvu:f:")) != -1) {
        switch (opt) {
            case 's':   outputForSnerc = true;
                        outputCSV = false;
                        break;
            case 'd':   outputOaDirect = true;
                        break;
            case 'c':   outputCSV = true;
                        outputForSnerc = false;
                        break;
            case 'f':   outFileName = optarg;
                        break;
            case 'a':   outputAppend = true;
                        break;
            case 'm':   outputMuxes = true;
                        break;
            case 'v':   outputVregs = true;
                        break;
            case 'u':   driveSupplyMinLevel = atoi(optarg);
                        break;
            default:    break;
        }
    }

    if (argc - optind < 4) {
        repError(cerr, usage);
        return EX_USAGE;
    }
    
    std::streambuf *coutbuf = cout.rdbuf();
    std::ofstream outFile;
    if (outFileName != "") {
        outFile.open(outFileName, std::ofstream::trunc);
        cout.rdbuf(outFile.rdbuf());
    }

    argv += optind;

    map<string, string> libPathMap;
    initOpenLibsList(argv[3], libPathMap, const_cast<char*>(usage));
    
    map<string, const oaDesign*> cellsInDes;
    oaDesign* des = spOpenDesign(argv[0], argv[1], argv[2], 'r');
    if (des == NULL) {
        repError(cerr, string("could not open design: lib=") + argv[0] + " cell=" + argv[1] + "view=" + argv[2]);
        cout.rdbuf(coutbuf);
        return EX_DATAERR;
    }
    getCellsInDesign(des, &cellsInDes);

    try {
        map<string, string> csets;//   = buildCsetMap(cellsInDes, argv[1]);
        // output vreg csets first, so that if users defined them in virtuoso, they'll override the automatically generated csets
        if (outputVregs) {
            addVregCsets(&csets, cellsInDes);
        }
        if (outputForSnerc) {
            addProcessCsets(&csets, des, argv[1]);
            createSkipCells(argv[3], cellsInDes);
        }
        if (driveSupplyMinLevel > 0) {
            decideChecksToRun(&csets, des, static_cast<unsigned>(driveSupplyMinLevel));
        }
        if (outputMuxes) {
            addMuxCsets(&csets, cellsInDes);
        }
        if (outputCSV) {
            outputCSVFile(csets);
        } else {
            outputCsetFile(csets, outputForSnerc, outputOaDirect, outputAppend);
        }
    } catch (std::exception& e) {
        cout.rdbuf(coutbuf);
        repError(cerr, e.what());
        return EX_SOFTWARE;
    }

    cout.rdbuf(coutbuf);
    return 0;
}

static void getCellsInDesign(oaDesign* des, map<string, const oaDesign*>* cellsInDes) {
    oaNativeNS oaNS;
    oaString cellName;
    des->getCellName(oaNS, cellName);
    (*cellsInDes)[string(cellName)] = des;

    oaBlock* topBlock = des->getTopBlock();
    oaIter<oaInst> it = topBlock->getInsts();
    oaInst* curInst;
    
    while((curInst = it.getNext())) {
        curInst->getCellName(oaNS, cellName);
        if (cellsInDes->find(string(cellName)) == cellsInDes->end()) {
            oaString libName;
            oaString viewName;
            
            curInst->getLibName(oaNS, libName);
            curInst->getViewName(oaNS, viewName);

            oaDesign* nextDes = spOpenDesign(
                    string(libName), string(cellName), string(viewName), 'r'
                    );
            if (nextDes) {
                getCellsInDesign(nextDes, cellsInDes);
            }
        }
    }
}

static map<const oaNet*, set<const oaNet*>> recognizePassgates(const oaBlock* block) {
  static const regex psgtRe("^.*M[pn]psgt.*$");
  const char* srcName = "S";
  const char* drnName = "D";

  oaNativeNS oaNS;
  oaName srcOaName(oaNS, srcName);
  oaName drnOaName(oaNS, drnName);
  map<const oaNet*, set<const oaNet*>> outputToInputs;

  for (auto const& inst : block->getInsts()) {
    oaString libName;
    inst->getLibName(oaNS, libName);
    if (libName == "basic") {
      continue;
    }

    oaString instName;
    inst->getName(oaNS, instName);
    if (!regex_match(static_cast<const oaChar*>(instName), psgtRe)) {
      continue;
    }
    auto const& drnInstTerm = oaInstTerm::find(inst, drnOaName);
    if (!drnInstTerm || !drnInstTerm->getNet()) {
      continue;
    }
    auto const& srcInstTerm = oaInstTerm::find(inst, srcOaName);
    if (!srcInstTerm || !srcInstTerm->getNet()) {
      continue;
    }

    auto& inputs = outputToInputs.insert({drnInstTerm->getNet(), {}}).first->second;
    inputs.insert(srcInstTerm->getNet());
  }

  return outputToInputs;
}

static bool isCellPassGateStructure(const oaBlock* block) {
    oaNativeNS oaNS;

    regex psgtRe("^.*M[pn]psgt.*$");
    unsigned psgtInstsNum = 0;
    unsigned totalInstsNum = 0;
    for (auto* inst : block->getInsts()) {
        oaString libName;
        inst->getLibName(oaNS, libName);
        if (libName == "basic") {
            continue;
        }

        totalInstsNum++;
        oaString instName;
        inst->getName(oaNS, instName);
        cmatch matches;
        if (regex_match(static_cast<const oaChar*>(instName), matches, psgtRe)) {
            psgtInstsNum++;
        }
    }
    oaString cellName;
    block->getDesign()->getCellName(oaNS, cellName);
    return (psgtInstsNum == totalInstsNum) && (psgtInstsNum > 0);
}

using std::ifstream;
static vector<string> split(const string& str, char delim) {
    vector<string> result;
    stringstream ss;
    ss.str(str);

    string tmp;    
    while(std::getline(ss, tmp, delim)) {
        if (!tmp.empty()) {
            result.push_back(tmp);
        }
    }
    
    return result;
}

static map<string, string> buildCsetMap(const map<string, const oaDesign*>& cells, const string& top) {
    map<string, string> result;
    map<string, const oaDesign*>::const_iterator it;
    map<string, unsigned int> cellNameIndexMap;
    string cset2formatPath = string("csetFormats2skill.pl");
    string cfgPath = goCsetSite + string("/CFG.def");
    string csvPath = "./.MHgetCsetsTmp.csv";
    string cmd = cset2formatPath + string(" -c++ < ") + cfgPath + string(" > ") + csvPath;

    // Find the key for each cset (cell name field)
    if (system(cmd.c_str())) {
      throw std::runtime_error("could not find cset formates (failed to run csetFormats2skill: " + cmd + ")");
    }
    ifstream file(csvPath.c_str());
    while (1) {
        string name;
        int i;
        file >> name;
        file >> i;
        if (!file.good()) {
            break;
        }
        cellNameIndexMap[name] = i;
    }
    system("rm ./.MHgetCsetsTmp.csv");

    for (it = cells.begin(); it != cells.end(); ++it) {
        oaNativeNS oaNS;
        oaString cellName;
        it->second->getCellName(oaNS, cellName);

        static oaString csetName = "csets";
        oaProp* csetProp = oaProp::find(it->second, csetName);
        if (csetProp) {
            oaString csetName;
            csetProp->getName(csetName);
            
           // if (csetName == "netercNotFCAddPinsVoltage" && cellName != top.c_str()) {
           //     continue;
           // }

            oaIter<oaProp> pt = csetProp->getProps();
            oaProp* curProp;
            while((curProp = pt.getNext())) {
                oaString propName, propVal;
                curProp->getName(propName);
                curProp->getValue(propVal);
                
                vector<string> values = split(string(propVal), ';');
                map<string, unsigned int>::iterator it = cellNameIndexMap.find(string(propName));

                //assume cellName is first index for csets that don't appear in snerc/CFG.def
                unsigned int cellNameIndex = (it != cellNameIndexMap.end()) ?
                    it->second :
                    0;
                for (unsigned int i = 0; i < values.size(); ++i) {
                    result[string(propName)] += string(";");
                    vector<string> tokens = split(values[i], ',');
                    for (unsigned int j = 0; j < tokens.size(); ++j) {
                        if (j != 0) {
                            result[string(propName)] += string(",");
                        }
                        if (j == cellNameIndex) {
                            result[string(propName)] += string ("\"") + string(cellName) + string("\"");
                            if (tokens[j] != " ") {
                               result[string(propName)]+= string(",");
                            }
                        } 
                        result[string(propName)] += tokens[j];
                    }
                }
            }
        }
    }
    return result;
}

static map<string, string> getAllTerms(const oaDesign* des) {
  map<string, string> result;

  oaBlock* top = des->getTopBlock();
  oaIter<oaTerm> it = top->getTerms();
  oaTerm* curTerm;

  oaCdbaNS oaNS;

  it = top->getTerms();
  while((curTerm = it.getNext())) {
    oaString termName;
    curTerm->getName(oaNS, termName);

    result[string(termName)] = curTerm->getTermType().getName();
  }

  if (result.find("VDD") != result.end()) {
    result["VDD"] = "inout";
  }
  if (result.find("VSS") != result.end()) {
    result["VSS"] = "inout";
  }

  return result;
}

template <typename T>
vector<T> asVector(const boost::property_tree::ptree& pt, const boost::property_tree::ptree::key_type& key) {
  vector<T> res;
  for (auto const& item : pt.get_child(key)) {
    res.push_back(item.second.get_value<T>());
  }
  return res;
}

class PinsVoltageTable {
public:
    bool isInterfaceVoltageDefined(const string& cellName, const string& portName) {
        return any_of(_pinsVoltage.begin(), _pinsVoltage.end(), [&](auto const& pv) {
            return !fnmatch(pv.cellPattern.c_str(), cellName.c_str(), 0) && !fnmatch(pv.portPattern.c_str(), portName.c_str(), 0);
            });
    }

    void addFromCset(std::istream& is) {
        using boost::property_tree::ptree;
        using boost::property_tree::json_parser::read_json;
        ptree csetPtree;
        read_json(is, csetPtree);
        for (const ptree::value_type& line : csetPtree.get_child("netercNotFCAddPinsVoltage")) {
            auto const& parsedLine = asVector<string>(line.second, "");
            _pinsVoltage.push_back({parsedLine[0], parsedLine[1], parsedLine[2], parsedLine[3]});
        }
    }

    string asCset() {
        string value;
        for (auto const& pv : _pinsVoltage) {
            value += ";";
            value += '"' + pv.cellPattern + "\",";
            value += '"' + pv.portPattern + "\",";
            value += pv.low + ',';
            value += pv.high;
        }
        return value;
    }

private:
    struct AddPinsVoltage {
        string cellPattern;
        string portPattern;
        string low;
        string high;
    };
    vector<AddPinsVoltage> _pinsVoltage;
};

static void addProcessCsets(map<string, string>* csetMapP, const oaDesign* des, const string& cellName) {
    PinsVoltageTable pinsVoltageTable;

    char projCsetFileName[] = "/tmp/neterc_netercNotFCAddPinsVoltage_XXXXXX";
    auto fd = mkstemp(projCsetFileName);
    if (system((nseRoot + string("/bin/flow_utils/configCollector.pl neterc -v=netercNotFCAddPinsVoltage > ") + projCsetFileName).c_str())) {
        repError(cerr, "Failed to run configCollector.pl, initial netercNotFCAddPinsVoltage cset considered empty");
    } else {
      ifstream projCset(projCsetFileName);
      pinsVoltageTable.addFromCset(projCset);
    }
    close(fd);
    unlink(projCsetFileName);

    // for convenience
    map<string, string>& csetMap = *csetMapP;
    map<string, string> termMap = getAllTerms(des);
    set<string> nonOutTerms;
    map<string, string>::const_iterator it;
    for (it = termMap.begin(); it != termMap.end(); ++it) {
        if (it->second != "output") {
            nonOutTerms.insert(it->first);
        }
    }
    
    // Supply Table csets
    
    csetMap["powerSignals"] += ";\"VDD__matchSign__\"";
    csetMap["powerSignals"] += ";\"VREG__matchSign__\"";
    csetMap["groundSignals"] += ";\"VSS__matchSign__\"";
    csetMap["groundSignals"] += ";\"__matchSign__GND__matchSign__\"";
    /*map<string, pair<double, double>>::const_iterator jt;
    for (jt = supplyTable.begin(); jt != supplyTable.end(); ++jt) {
        if (jt->first.substr(0, 3) != string("VDD")) {
            continue;
        }
        csetMap["powerSignals"] += ";\"" + jt->first + "\"";
    }
    
    for (jt = supplyTable.begin(); jt != supplyTable.end(); ++jt) {
		if (jt->first.substr(0, 3) != string("VSS")) {
			continue;
		}
		csetMap["groundSignals"] += ";\"" + jt->first + "\"";
	}*/
    
    oaNativeNS oaNS;
    oaString topName;
    des->getCellName(oaNS, topName);

    regex r(R"(^VREG.*?(\d+)P(\d+).*$)");
    cmatch matches;
    for(it = termMap.begin(); it != termMap.end(); ++it) {
        if (regex_match(it->first.c_str(), matches, r)) {
            string volt = string(matches[1]) + "." + string(matches[2]);
            csetMap["netercNotFCAddPinsVoltage"] += ";\"" + string(topName) + "\",\"" + it->first + "\"," + volt + "," + volt;
        }
    }
    set <string> ::const_iterator kt ;

    csetMap["supplyPathSingleExcludeCells"] += ";\"" + string(topName) + "\"";

//    for (it = termMap.begin(); it != termMap.end(); ++it) {
//    	if (it->first.substr(0, 4) != string("VREG")) {
//			continue;
//		}
//	}

//    for (it = termMap.begin(); it != termMap.end(); ++it) {
//    	if (it->first.substr(0, 1) == string("V") || (it->second != "inputOutput" && it->second != "inout")) {
//			continue;
//		}
//		csetMap["powerSignals"] += ";\"" + it->first + "\"";
//	}
    
    for (it = termMap.begin(); it != termMap.end(); ++it) {
        if (it->second == "input") {
          continue;
        }
        map<string, string>::iterator cmIt = csetMap.find("powerSignals");
        map<string, string>::iterator cmJt = csetMap.find("groundSignals");
        if (cmIt != csetMap.end() && cmIt->second.find(string("\"") + it->first + "\"") != string::npos) {
            continue;
        }
        if (cmJt != csetMap.end() && cmJt->second.find(string("\"") + it->first + "\"") != string::npos) {
            continue;
        }
        csetMap["supplyPathTieAny"] += ";\"" + string(topName) + "\",\"" + it->first + "\"";
    }

    for (kt = nonOutTerms.begin(); kt != nonOutTerms.end(); ++kt) {
//        if (supplyTable.find(*kt) != supplyTable.end()) {
//            continue;
//        }
        map<string, string>::iterator cmIt = csetMap.find("powerSignals");
        map<string, string>::iterator cmJt = csetMap.find("groundSignals");
        if (cmIt != csetMap.end() && cmIt->second.find(string("\"") + *kt + "\"") != string::npos) {
            continue;
        }
        if (cmJt != csetMap.end() && cmJt->second.find(string("\"") + *kt + "\"") != string::npos) {
            continue;
        }
        csetMap["consistWaiverOutPortVolt"] += ";\"" + string(topName) + "\", \"" + *kt + "\"";
    }
}

static unordered_map<const oaBlock*, unsigned>::iterator
maxDepthAux(const oaBlock* block, unordered_map<const oaBlock*, unsigned>& blockDepthMap) {
    static oaNativeNS oaNS;
    unsigned maxDepthInBlock = 0;
    
    for (auto inst : block->getInsts()) {
        oaString libName, cellName, viewName;
        auto instMaster = inst->getMaster();
	if (!instMaster->isValid())continue;
        instMaster->getLibName(oaNS, libName);
        instMaster->getCellName(oaNS, cellName);
        instMaster->getViewName(oaNS, viewName);
        auto instMasterBlock = spOpenDesign(string(libName), string(cellName), string(viewName), 'r')->getTopBlock();
        auto it = blockDepthMap.find(instMasterBlock);
        if (it == blockDepthMap.end()) {
            it = maxDepthAux(instMasterBlock, blockDepthMap);
        }
        if (it->second > maxDepthInBlock) {
            maxDepthInBlock = it->second;
        }
    }
    
    return blockDepthMap.insert({block, maxDepthInBlock + 1}).first;
}

static unsigned maxDepth(const oaBlock* block) {
    unordered_map<const oaBlock*, unsigned> blockDepthMap;
    return maxDepthAux(block, blockDepthMap)->second;
}

static void decideChecksToRun(map<string, string>* csetMap, const oaDesign* des, unsigned driveSupplyMinDepth) {
    using boost::property_tree::ptree;
    using boost::property_tree::json_parser::read_json;

    char tmpFileName[] = "/tmp/neterc_all_checks_XXXXXX";
    auto fd = mkstemp(tmpFileName);
    if (fd == -1) {
        repError(cerr, "Could not create temporary file (when trying to run configCollector.pl, no change will be made to netercChecks");
        return;
    }
    if (system((nseRoot + string("/bin/flow_utils/configCollector.pl neterc -v=netercAllChecks > ") + string(tmpFileName)).c_str())) {
        repError(cerr, "Could not run configCollector.pl, no change will be made to netercChecks");
        close(fd);
        return;
    }
    close(fd);

    auto depth = maxDepth(des->getTopBlock());
    string netercChecksValue;
    ptree netercChecksPtree;
    read_json(tmpFileName, netercChecksPtree);
    unlink(tmpFileName);
    auto netercChecks = asVector<string>(netercChecksPtree, "netercAllChecks");
    for (auto const& checkName : netercChecks) {
      if (depth >= driveSupplyMinDepth || checkName != "driveSupply") {
        netercChecksValue += string("\"") + checkName + "\";";
      }
    }
    (*csetMap)["netercChecks"] = netercChecksValue.substr(0, netercChecksValue.size()-1);
    (*csetMap)["netercAllChecks"] = netercChecksValue.substr(0, netercChecksValue.size()-1);
}

// precondition: all the instances in block are mos (and therefore have SRC, DRN ports)
static void createMuxCset(map<string, string>* csetMap, const oaBlock* block) {
  using namespace std::literals::string_literals;
  oaNativeNS oaNS;

  oaString cellName;
  block->getDesign()->getCellName(oaNS, cellName);
  for (auto const& psgtPair : recognizePassgates(block)) {
    string csetVal;
    oaString netName;
    auto const& outputNet = psgtPair.first;
    auto const& inputs = psgtPair.second;
    outputNet->getName(oaNS, netName);

    csetVal += string("\"") + static_cast<const oaChar*>(cellName) + "\",\"" +
      static_cast<const oaChar*>(netName) + "\",[";
    if (inputs.size() == 1) {
      auto const& inputNet = *inputs.begin();
      inputNet->getName(oaNS, netName);
      csetVal += "\""s + static_cast<const oaChar*>(netName) + "\"";
      csetVal += ",\""s + static_cast<const oaChar*>(netName) + "\"";
    } else {
      bool first = true;
      for (auto const& inputNet : inputs) {
        inputNet->getName(oaNS, netName);
        if (!first) {
          csetVal += ",";
        }
        csetVal += "\""s + static_cast<const oaChar*>(netName) + "\"";
        first = false;
      }
    }
    csetVal += "]";
    (*csetMap)["netercMuxes"] += ";" + csetVal;
  }
}

static void addMuxCsets(map<string, string>* csetMap, const map<string, const oaDesign*>& cellsInDes) {
    for (auto& desPair : cellsInDes) {
        const oaDesign* des = desPair.second;
        const oaBlock* block = des->getTopBlock();
        if (isCellPassGateStructure(block)) {
            createMuxCset(csetMap, block);
        }
    }
}

static string buildString(string t) {
    return t;
}

template <typename ...Strings>
static string buildString(string first, Strings... strs) {
    return first + "," + buildString(strs...);
}

static void addVregCsets(map<string, string>* csetMap, const map<string, const oaDesign*>& cellsInDes) {
    static const regex vreg_rex(R"(^VREG.*?(\d+)P(\d+)(?:\D.*)?$)");

    oaNativeNS oaNS;
    oaString cellName, netName;

    cmatch matches;
    for (auto const& desPair : cellsInDes) {
        const oaDesign* des = desPair.second;
        const oaBlock* block = des->getTopBlock();
        
        des->getCellName(oaNS, cellName);
        for (auto net : block->getNets()) {
            if (!net->getTerms().isEmpty()) {
                // only want closing vregs
                continue;
            }
            net->getName(oaNS, netName);
            // add to netercVregs when (cell, net) is not already defined
            if (regex_match(static_cast<const char*>(netName), matches, vreg_rex)) {
                auto it = csetMap->find("netercVregs");
                if (it == csetMap->end()) {
                    it = csetMap->insert(std::make_pair("netercVregs", "")).first;
                }
                string cellNameStr = string("\"") + static_cast<const char*>(cellName) + '"';
                string netNameStr = string("\"") + static_cast<const char*>(netName) + '"';
                string voltString = string(matches[1]) + "." + string(matches[2]);
                string csetValue = buildString(cellNameStr, netNameStr, voltString, voltString);
                it->second = csetValue + ";" + it->second;
            }
        }
    }
}

// scalarize all terms (and their nets), and for each output bit create inverter to connect the term to power and ground
void recreateCell(oaDesign* des) {
    oaNativeNS oaNS;
    oaBlock* top = des->getTopBlock();
    
    oaDesign* invMaster = spOpenDesign("stdcells_08", "invd1_lvt", "symbol", 'r');
    if(!invMaster) {
      repError(cerr, "symbol of cell:invd1_lvt lib:stdcells_08 must be exists");
    }
    assert(invMaster != nullptr);
    
    for (auto inst : top->getInsts()) {
        inst->destroy();
    }
    
    for (auto instHeader : top->getInstHeaders()) {
        instHeader->setMaster(NULL, NULL, NULL);
    }
    
    for (auto net : top->getNets()) {
        if (net->getPins().isEmpty()) net->destroy();
    }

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

static void createSkipCells(string cdslib, const map<string, const oaDesign*>& cellsInDes) {
    size_t found = cdslib.find_last_of("/\\");
    string baseSkipsPath = cdslib.substr(0,found) + "/.nseSnercGUI.d";
    
    oaNativeNS oaNS;
    set<string> libs;
    oaString cellName,libName;
    for (auto& desPair : cellsInDes) {
      const oaDesign* des = desPair.second;
      des->getCellName(oaNS, cellName);
      des->getLibName(oaNS, libName);
      if (libName != "rtl_blocks") {
        continue;
      }
      oaLib *skipBlocksLibNew, *skipBlocksLib;
      oaScalarName libName1(oaNS, (string(libName) + "_mhsnercgui").c_str());
      if (libs.insert(string(libName)).second) {
        skipBlocksLib = oaLib::find(oaScalarName(oaNS, libName));
        if (!skipBlocksLib) continue;
        // this lib shouldn't appear on the user's path, so it's necessary (and safe) to 'open' rather than 'find'
        string newSkipsPath = baseSkipsPath + "/" + string(libName);
        if (oaLib::exists(oaString(newSkipsPath.c_str()))) {
          skipBlocksLibNew = oaLib::open(libName1, oaString(newSkipsPath.c_str()));
        } else {
          skipBlocksLibNew = oaLib::create(libName1, oaString(newSkipsPath.c_str()), oacSharedLibMode, "oaDMFileSys");
        }
        assert(skipBlocksLibNew);
        skipBlocksLib->getAccess(oacReadLibAccess);
      }
      oaDesign* des2 = spOpenDesign(string(libName), string(cellName), "schematic", 'r');
      if (des2 != nullptr) {
        recreateCell(des2);
        des2->saveAs(libName1, oaScalarName(oaNS, cellName), oaScalarName(oaNS, "schematic"));
      }
    }
    
    system(("/bin/cp -f " + cdslib + " " + baseSkipsPath + "/cds.lib").c_str());
    std::ofstream f(baseSkipsPath + "/cds.lib", std::ios_base::app);
    for (auto const& lib : libs) {
      f << "UNDEFINE " << lib << '\n';
      f << "DEFINE " << lib << ' ' << baseSkipsPath << '/' << lib << '\n';
    }
}

static void outputCsetFile(const map<string, string>& csets, bool forSnercRun, bool oaDir, bool outputCsetAppend) {
    map<string, string>::const_iterator it;
    for (it = csets.begin(); it != csets.end(); ++it) {
        vector<string> values = split(it->second, ';');
        vector<string>::const_iterator jt;
        cout << "cset ";
        if (outputCsetAppend || it->first == "netercNotFCAddPinsVoltage") {
            cout << '+';
        }
        cout << it->first << " [ \\\n";
        for (jt = values.begin(); jt != values.end(); ++jt) {
            if (jt != values.begin()) {
                cout << ", \\\n";
            }
            if (jt->find(',') != string::npos || it->first == "supplyPathSingleExcludeCells") {
                cout << "  [" << *jt << "]";
            } else {
                cout << "  " << *jt;
            }
        }
        cout << "\\\n]\n";
    }
    if (forSnercRun) {
        cout << "cset connectAllOpensByText 2\n";
        cout << "cset netercShowMaster 1\n";
        if (oaDir) {
            cout << "cset schFormat \"OA_DIRECT\"\n";
        }
    }
}

static void outputCSVFile(const map<string, string>& csets) {
    map<string, unsigned int> cellNameIndexMap;
    string cset2formatPath = string("csetFormats2skill.pl");
    string cfgPath = goCsetSite + string("/CFG.def");
    string csvPath = "./.MHgetCsetsTmp.csv";
    string cmd = cset2formatPath + string(" -c++ < ") + cfgPath + string(" > ") + csvPath;

    // Find the key for each cset (cell name field)
    system(cmd.c_str());
    ifstream file(csvPath.c_str());
    while (1) {
        string name;
        int i;
        file >> name;
        file >> i;
        if (!file.good()) {
            break;
        }
       cellNameIndexMap[name] = i;
    }
    unlink("./.MHgetCsetsTmp.csv");

    map<string, string>::const_iterator it;
    for (it = csets.begin(); it != csets.end(); ++it) {
        vector<string> values = split(it->second, ';');
        vector<string>::const_iterator jt;
        map<string, unsigned int>::const_iterator kt = cellNameIndexMap.find(it->first);
        for (jt = values.begin(); jt != values.end(); ++jt) {
            string cellName;
            if (kt != cellNameIndexMap.end()) {
                vector<string> tokens = split(*jt, ',');
                cellName = tokens[kt->second];
                cellName = cellName.substr(1, cellName.size() - 2);
            } else {
                cellName = "-";
            }
            cout << cellName << " ; "  << it->first << " ; " << *jt << '\n';
        }
    }
}

#define VERIFY_ENV_VAR(cppVarName, envVarName) do {\
    cppVarName = getenv(#envVarName); \
    if (!cppVarName) { \
        repError(cerr, #envVarName " not defined"); \
        return false; \
    } \
} while (0)
    
static bool verifyEnvironment() {
    VERIFY_ENV_VAR(nseRoot, NSE_ROOT);
    VERIFY_ENV_VAR(goCsetSite, GO_NSE_CSET_ALL_SITE);
    VERIFY_ENV_VAR(goCsetProjectSite, GO_NSE_CSET_PROJECT_SITE);
    return true;
}

