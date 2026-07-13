/*#include <iostream>
 #include <vector>
 #include <list>
 #include <map>
 #include <dirent.h>
 #include <stdlib.h>
 #include <errno.h>
 #include <regex.h>
 #include <sys/types.h>
 #include <sys/inotify.h>

 */
#include "globfunction.h"

using namespace std;
using namespace oa;

vector<string> getParseTechFile(string fileName) {
	vector<string> vec;
	FILE * pFile= fopen(fileName.c_str(), "r");
	int c;
	string tempStr = "";
  	if (pFile==NULL) perror ("Error opening file");
  	else {
    		do {
      			c = getc(pFile);
      			if (c > 43 && c < 123) tempStr+=char(c);
			else tempStr = "";
			if (tempStr == "techLibName") {
				tempStr = "";
				getc(pFile);
				break;
			}
    		} while (c != EOF);
		do {
      			c = getc(pFile);
			tempStr+=char(c);
      			if (! (c > 43 && c < 123) ) break;
    		} while (c != EOF);
		if (tempStr.substr(0, tempStr.size() - 1).compare("cdsDefTechLib") == 0) {
			tempStr = "";
		        do {
              			c = getc(pFile);
        			tempStr+=char(c);
              			if (! (c > 43 && c < 123) ) break;
            		} while (c != EOF);
		}
	}
    	fclose (pFile);
	vec.push_back(tempStr.substr(0, tempStr.size() - 1));
	if (tempStr.find("ML") != string::npos) tempStr = tempStr.substr(0, tempStr.size() - 3);
	vec.push_back(tempStr);
	return vec;
}
bool isExcluded(oaString libPath, oaString libName, bool toExcludeRTL) {
	if(!getenv("PROCESS") || !getenv("PROJECT")) {
		cout << "-I- PROCESS or PROJECT not defind!" << endl;
		return 0;
	}
	vector<string> vaultarr = split(string(libPath), "/");
	if (vaultarr.size() < 3) return 0;
    if (vaultarr[0] == "home") return 0;
	if (vaultarr[4].compare("add") == 0) return 0;
	bool temp = (vaultarr[2].compare(string(getenv("PROCESS"))) == 0 || vaultarr[2].compare("site") == 0
			|| vaultarr[1].compare("cad") == 0 || vaultarr[0].compare("chipDesign") == 0);
	if (toExcludeRTL)
		return (temp || (string(libName).compare("rtl_blocks") == 0) || (string(libName).compare(string(getenv("PROJECT")) + "_rtl_blocks") == 0));
	else
		return temp;
}
vector<string> split(string str, const char *delimiter) {
	vector<string> vec;
	char *buff = (char*) malloc(str.size() + 1);
	strcpy(buff, str.c_str());
	char *p = strtok(buff, delimiter);
	while (p != NULL) {
		vec.push_back(string(p));
		p = strtok(NULL, delimiter);
	}
	free(buff);
	return vec;
}

vector<string> splitWS(string str) {
	vector<string> vec;
	
	string buf;
    	stringstream ss(str);
    	while (ss >> buf) vec.push_back(buf);
	
	return vec;
}

unsigned long strhash(unsigned char *str) {
    unsigned long hash = 5381;
    int c;

    while (c = *str++) {
        hash = ((hash << 5) + hash) + c; /* hash * 33 + c */
    }

    return hash;
}

string getLatestCheckinUser(string libName, string cellName, string viewName) {
	string area = "";
	if (strncmp(getenv("WS"), "reflibs", 7) == 0) {
		area = "reflibs";
	} else {
		area = "dfii";
	}
	string vault = "/usr/be_sync/sync_db/sserv/2647/server_vault/Projects/"
			+ string(getenv("PROJECT")) + "/" + area + "/" + libName + "/" + cellName + "/"
			+ viewName + ".sync.cds.rca";
	ifstream in(vault.c_str());
	string line, user = "";
	if (in.is_open()) {
		while (in.good()) {
			getline(in, line);
			if (line == string(""))
				continue;
			if (line.find("headname") != string::npos) {
				user = line.substr(9, line.size() - 10);
				break;
			}
		}
		in.close();
	}
	return user;
}

void splitcontent(string line, map<string, string> &strmap) {
	string name = "";
	string version = "";
	char *buff = (char*) malloc(line.size() + 1);
	strcpy(buff, line.c_str());
	char *temp = strtok(buff, "<");
	if (!strstr(temp, ".sync.cds"))
		return;
	if (temp)
		name = string(temp);
	strtok(NULL, "<");
	strtok(NULL, "<");
	strtok(NULL, "<");
	temp = strtok(NULL, "<");
	if (temp)
		version = string(temp);
	buff = (char*) malloc(name.size() + 1);
	strcpy(buff, name.c_str());
	temp = strtok(buff, ">");
	if (temp)
		name = string(temp);
	buff = (char*) malloc(version.size() + 1);
	strcpy(buff, version.c_str());
	temp = strtok(buff, ">");
	if (temp)
		version = string(temp);
	strmap[name] = version;
}

map<string, string> readcontent(string contentfile) {
	ifstream in(contentfile.c_str());
	string line;
	map<string, string> result;
	if (in.is_open()) {
		while (in.good()) {
			getline(in, line);
			if (line == string(""))
				continue;
			splitcontent(line, result);
		}
		in.close();
	}
	return result;
}

void sumbitLib(map<char, string> options, oaObjectArray* IcellsArray, FILE ** fp) {
		
	oaNativeNS oaNs;
	oaLib *lib;
	oaScalarName libNameS;
	vector<string> baseLibs;
	baseLibs.push_back("basic");
	char mirrorpath1[256];
	char *res = realpath((string(getenv("NSE_PROC_ROOT")) + "/." + string(getenv("PROCESS")) + ".dm").c_str(), mirrorpath1);
	vector<string> techlib = getParseTechFile(res);
	for(unsigned int i = 0; i < techlib.size(); i++) {baseLibs.push_back(techlib[i]);}
	baseLibs.push_back(options['l']);
	for(unsigned int i = 0; i < baseLibs.size(); i++) {
		libNameS.init(oaNs, baseLibs[i].c_str());
		lib = oaLib::find(libNameS);
		lib->getAccess(oacReadLibAccess, 0);
	}
	
	oaIter<oaCell> cIter(lib->getCells());
	while (oaCell *cell = cIter.getNext()) {
		oaString cellName;
		cell->getName(oaNs, cellName);
		oaDesign *des = spOpenDesign(options['l'], string(cellName), "schematic", 'r');
		if(des) IcellsArray->append(des);
	}
	if (*fp) {
		*fp = fopen(("/tmp/tempForSubmit." + string(getenv("USER"))).c_str(), "w");
		if (fp == NULL) return;
	}
}

void submitLibCell(map<char, string> options, oaObjectArray &IcellsArray, FILE **fp) {
	getHierTree(options, IcellsArray);
	if (*fp) {
		*fp = fopen(("/tmp/tempForSubmit." + string(getenv("USER"))).c_str(), "w");
		if (fp == NULL) return;
	}
}

void submitCell(map<char, string> options, oaObjectArray &IcellsArray, FILE **fp) {
	getHierTree(options, IcellsArray, 0);
	if (*fp) {
		*fp = fopen(("/tmp/tempForSubmit." + string(getenv("USER"))).c_str(), "w");
		if (fp == NULL) return;
	}	
}

map<string, string> setInheritMap(oaObjectArray &IcellsArray) {

	vector<string> supplyArr;

	supplyArr.push_back("VDD");
	supplyArr.push_back("VSS");
	supplyArr.push_back("BVDD");
	supplyArr.push_back("BVSS");
	vector<string> IbubbleAndStackVec, ItermAndAssignVec;
	map<string, string> IinheritMap;
	oaNativeNS oaNs;
	oaString libPath, libName, cellName, viewName;
	oaScalarName libNameS, cellNameS, viewNameS;
	oaDesign *design;

	for (oaUInt4 i = 0; i < IcellsArray.getNumElements(); i++) {

		oaObject *obj = IcellsArray[i];
		design = (oaDesign*) obj;
		design->getLibName(libNameS);
		design->getCellName(cellNameS);
		design->getViewName(viewNameS);
		libNameS.get(libName);
		cellNameS.get(cellName);
		viewNameS.get(viewName);

		oaLib *lib = design->getLib();
		lib->getFullPath(libPath);
		if(isExcluded(libPath,libName)) continue;

		if (string(viewName).compare("schematic") != 0 && string(viewName).compare("cmos_sch") != 0) {
			cout << "-E- viewname must be schematic. view is: " << viewName << " in cell: " << cellName<< endl;
			exit(1);
		}

		oaBlock *blk = design->getTopBlock();
		if (!blk->isValid())
			continue;
		oaString instName, instLibName, instCellName;

		//foreach instHeader in the cell check if have Inherit-cell and remeber it in IinheritMap
		oaIter<oaInstHeader> instHeaderIter(blk->getInstHeaders());
		while (oaInstHeader *inst = instHeaderIter.getNext()) {
			inst->getCellName(oaNs, instCellName);
			for(unsigned int i = 0; i < supplyArr.size(); i++) {
				if (strncmp(string(instCellName).c_str(), (supplyArr[i] + "_inherit").c_str(), 11)
						== 0) {
					IinheritMap[string(cellName) + " " + supplyArr[i]] = supplyArr[i];
				}
			}
		}

		map<string, int> flagTermMap, flagBubbleMap;
		//foreach instanse in the cell check if stack to inherit (if not bubble up to father) and remeber it in IinstsMap
		map<string, string> IinstsMap, flagStackMap, flagAssignMap;
		oaIter<oaInst> instIter(blk->getInsts());
		while (oaInst *inst = instIter.getNext()) {

			inst->getLibName(oaNs, instLibName);
			inst->getCellName(oaNs, instCellName);
			inst->getName(oaNs, instName);

			if (strncmp(string(instLibName).c_str(), "tsmcN", 5) != 0
					&& strncmp(string(instLibName).c_str(), "basic", 5) != 0) {
				oaString propName = "", propValue = "";
				map<string, int> flagInherit;
				for(unsigned int i = 0; i < supplyArr.size(); i++) {
					flagInherit[supplyArr[i]] = 0;
				}
				oaIter<oaAssignment> instAssign(inst->getAssignments());
				while (oaAssignment *assign = instAssign.getNext()) {
					oaSimpleName sval;
					assign->getName(propName);
					((oaAssignValue *) assign)->getValue(sval);
					sval.get(oaNs, propValue);
					for(unsigned int i = 0; i < supplyArr.size(); i++) {
						if (string(propName).compare(supplyArr[i]) == 0) {
							flagInherit[supplyArr[i]] = 1;
							flagStackMap[supplyArr[i]] = string(propValue);
							flagAssignMap[supplyArr[i]] = string(propValue);
							IinstsMap[supplyArr[i] + " " + string(propValue)] =
									IinstsMap[supplyArr[i] + " " + string(propValue)] + ", "
											+ string(instName);
						}
					}
				}
				//foreach instTerm if inherit term connect to net ruther then itself (and make it also bubble VSS->VSS!) it's stack.
				oaIter<oaInstTerm> instTerm(inst->getInstTerms());
				while (oaInstTerm *instterm = instTerm.getNext()) {
					instterm->getTermName(oaNs, propName);
					if (!instterm->getNet()->isValid())
						return IinheritMap;
					instterm->getNet()->getName(oaNs, propValue);
					for(unsigned int i = 0; i < supplyArr.size(); i++) {
						if (string(propName).compare(supplyArr[i]) == 0
								&& string(propValue).compare((supplyArr[i] + "!")) != 0
								&& string(propValue).find(("*" + supplyArr[i] + "!"))
										== string::npos) {
							flagInherit[supplyArr[i]] = 1;
							flagStackMap[supplyArr[i]] = string(propValue);
							IinstsMap[supplyArr[i] + " " + string(propValue)] =
									IinstsMap[supplyArr[i] + " " + string(propValue)] + ", "
											+ string(instName);
						}
					}
				}
				for(unsigned int i = 0; i < supplyArr.size(); i++) {
					if (flagInherit[supplyArr[i]] == 0
							&& IinheritMap[string(instCellName) + " " + supplyArr[i]].compare(
									supplyArr[i]) == 0) {
						IinstsMap[supplyArr[i] + " " + supplyArr[i]] = IinstsMap[supplyArr[i] + " "
								+ supplyArr[i]] + ", " + string(instName);
						flagBubbleMap[supplyArr[i]] = 1;
					}
				}
			}
		}

		//get cell terminals table - if it's a supply than this supply is stack on that cell.
		oaIter<oaTerm> termIter(blk->getTerms());
		while (oaTerm *term = termIter.getNext()) {
			oaString termName;
			term->getName(oaNs, termName);
			flagTermMap[string(termName)] = 1;
		}

		//if there is no Inherit-cell and one of the instanses is bubbled then the cell gets Inherit-cell
		for(unsigned int i = 0; i < supplyArr.size(); i++) {
			if (flagTermMap[supplyArr[i]] == 0 && flagBubbleMap[supplyArr[i]] == 1)
				IinheritMap[string(cellName) + " " + supplyArr[i]] = supplyArr[i];
		}
	}
	return IinheritMap;
}

namespace MTDK {
  bool isFillgenInstantiated(const oaDesign *design) {
    oaNativeNS oaNS;
    oaString cellName, instHeaderCellName;
    design->getCellName(oaNS, cellName);
    oaIter<oaInstHeader> instHeadersIter(design->getTopBlock()->getInstHeaders());
    while (oaInstHeader *instHeader = instHeadersIter.getNext()) {
      instHeader->getCellName(oaNS, instHeaderCellName);
      if (string(instHeaderCellName) == string(cellName) + "_fillgen") {
        return true;
      }
    }
    return false;
  }	
}

/**********************************************************************************************************************
#    ____            _           _    __                       ____        _               _ _
#   |  _ \ ___  _ __| |_ ___  __| |  / _|_ __ ___  _ __ ___   / ___| _   _| |__  _ __ ___ (_) |_
#   | |_) / _ \| '__| __/ _ \/ _` | | |_| '__/ _ \| '_ ` _ \  \___ \| | | | '_ \| '_ ` _ \| | __|
#   |  __/ (_) | |  | ||  __/ (_| | |  _| | | (_) | | | | | |  ___) | |_| | |_) | | | | | | | |_
#   |_|   \___/|_|   \__\___|\__,_| |_| |_|  \___/|_| |_| |_| |____/ \__,_|_.__/|_| |_| |_|_|\__|
#
***********************************************************************************************************************/
/*
//     ____                _                   _                ___
//    / ___|___  _ __  ___| |_ _ __ _   _  ___| |_ ___  _ __   ( _ )
//   | |   / _ \| '_ \/ __| __| '__| | | |/ __| __/ _ \| '__|  / _ \/\
//   | |__| (_) | | | \__ \ |_| |  | |_| | (__| || (_) | |    | (_>  <
//    \____\___/|_| |_|___/\__|_|   \__,_|\___|\__\___/|_|     \___/\/
//   |  _ \  ___  ___| |_ _ __ _ __ _   _  ___| |_ ___  _ __
//   | | | |/ _ \/ __| __| '__| '__| | | |/ __| __/ _ \| '__|
//   | |_| |  __/\__ \ |_| |  | |  | |_| | (__| || (_) | |
//   |____/ \___||___/\__|_|  |_|   \__,_|\___|\__\___/|_|
//Constructor and Destructor
 * */
Generic::Generic( ) {}
Generic::~Generic() {}

//     ____ _____ _____           ____  _____ _____
//    / ___| ____|_   _|         / ___|| ____|_   _|
//   | |  _|  _|   | |    _____  \___ \|  _|   | |
//   | |_| | |___  | |   |_____|  ___) | |___  | |
//    \____|_____| |_|           |____/|_____| |_|
//
//GETTERS AND SETTERS

string Generic::get_env_var( std::string const & key ) {
    char * val;
    val = getenv( key.c_str() );
    std::string retval = "";
    if (val != NULL) {retval = val;}
    return retval;
}

string Generic::getLCVString(oaString libName, oaString cellName, oaString viewName){
	string res = "";
	res += " -->" + libName + " " + cellName + " " + viewName + "\n";
	return res;
}
string Generic::getLCVString(string libName, string cellName, string viewName){
	string res = "";
	res += " -->" + libName + " " + cellName + " " + viewName + "\n";
	return res;
}

string Generic::getShiftedString(oaString libName, oaString cellName, oaString viewName) {
	string res = "";
	res += "      " + libName + " " + cellName + " " + viewName + "\n";
	return res;
}

string Generic::getShiftedString(oaString libName, oaString cellName, oaString viewName, string iMessage) {
	string res = "";
	res += "      " + libName + " " + cellName + " " + viewName + "\n" + iMessage.c_str() + "\n";
	return res;
}


string Generic::getShiftedString(string libName, string cellName, string viewName) {
	string res = "";
	res += "      " + libName + " " + cellName + " " + viewName + "\n";
	return res;
}

string Generic::getDescrLCIString(oaString libName, oaString cellName, oaString viewName) {
	string res = "";
	res += "      Library: "+libName+" Cell: "+cellName+" with instance: "+ viewName + "\n";
	return res;
}

string Generic::getDescrLCIString(string libName, string cellName, string viewName) {
	string res = "";
	res += "      Library: "+libName+" Cell: "+cellName+" with instance: "+ viewName + "\n";
	return res;
}

string Generic::getMessage(string errorId, oaString libName, oaString cellName, oaString viewName){
	string res = "";
	res += "check_"+errorId+": lib=>"+string(libName)+" cell=>"+string(cellName)+" view=>"+string(viewName);
	return res;
}

string Generic::getMessage(string errorId, string libName, string cellName, string viewName){
	string res = "";
	res += "check_"+errorId+": lib=>"+libName+" cell=>"+cellName+" view=>"+viewName;
	return res;
}

//CellwithAttribute = Generic::getLCVString(libName,cellName,viewName)'
//IvregnameRes = Generic::getLCVString(oaString(sLibName), oaString(sCellName), oaString(sViewName));

//+ "     net_name: " + string(netName) + "\n";

//    ____  _           _
//   |  _ \(_)___ _ __ | | __ _ _   _
//   | | | | / __| '_ \| |/ _` | | | |
//   | |_| | \__ \ |_) | | (_| | |_| |
//   |____/|_|___/ .__/|_|\__,_|\__, |
//               |_|            |___/
template<typename T>
void Generic::print_contents(const std::vector<T>& v) {
	char *separator = " ";
	if (!v.empty()) {
			std::copy(v.begin(), --v.end(), std::ostream_iterator<T>(std::cout, separator));
			std::cout << v.back() << "\n";
		}
	}
template<typename T>
void Generic::print_contents(const std::vector<T>& v, const char * const separator) {
		if (!v.empty()) {
			std::copy(v.begin(), --v.end(), std::ostream_iterator<T>(std::cout, separator));
			std::cout << v.back() << "\n";
		}
	}
