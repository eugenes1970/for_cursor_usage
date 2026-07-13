#include "cdsLibDebug.h"
#include <wordexp.h>

using namespace std;
using namespace oa;

/**
 *
 * @param argnum
 * @param arguments
 * @param options
 * @param usage
 * @return
 * @TODO change return statement. the loop exits when the conditions are not met but no return statement is ever given to warrent the function signature return statement
 * 		cannot change- legacy will set return to 1
 */
int spgetopt(int argnum, char **arguments, map<char, string> &options, char *usage) {
	int index, c;
	opterr = 0;
	optind = 0;

	while ((c = getopt(argnum, arguments, "l:c:v:d:g:D:C:m:o:")) != -1) {
		switch (c) {
		case 'l':
			options['l'] = optarg;
			break;
		case 'c':
			options['c'] = optarg;
			break;
		case 'v':
			options['v'] = optarg;
			break;
		case 'd':
			options['d'] = optarg;
			break;
		case 'g':
			options['g'] = optarg;
			break;
		case 'D':
			options['D'] = optarg;
			break;
		case 'C':
			options['C'] = optarg;
			break;
		case 'm':
			options['m'] = optarg;
			break;
		case 'o':
			options['o'] = optarg;
			break;
		case '?':
			if (optopt == 'l' || optopt == 'c' || optopt == 'v' || optopt == 'd' || optopt == 'g' || optopt == 'D' || optopt == 'C' || optopt == 'm' || optopt == 'o')
				fprintf(stderr, "Option -%c requires an argument.\n%s", optopt, usage);
			else if (isprint(optopt))
				fprintf(stderr, "Unknown option `-%c'.\n%s", optopt, usage);
			else
				fprintf(stderr, "Unknown option character `\\x%x'.\n%s", optopt, usage);
		default:
			exit(1);
		}
	}
	for (index = optind; index < argnum; index++)
		printf("Non-option argument %s\n%s", arguments[index], usage);
	if (options['l'] == "") {
		fprintf(stderr, "-E- libName must be defined.\n%s", usage);
		exit(1);
	}
	if (options['c'] == "") {
		return 1;
		fprintf(stderr, "-E- cellName must be defined.\n%s", usage);
		exit(1);
	}
	if (options['v'] == "") {
		fprintf(stderr, "-E- viewName must be defined.\n%s", usage);
		exit(1);
	}
	if (options['v'] != "schematic" && options['v'] != "layout") {
		fprintf(stderr, "-E- viewName must be schematic or layout.\n%s", usage);
		exit(1);
	}
	return 0;
}

string evalEnvString(string envString) {
	if (envString.find("$") != string::npos) {		
	        wordexp_t p;
          	char** w;
          	wordexp( envString.c_str(), &p, 0 );
		w = p.we_wordv;
		string result = "";
		for (size_t i=0; i<p.we_wordc;i++ ) result = w[i];
          	wordfree( &p );
		return result;
	}
	return envString;
}

string fixUnixPath(string unixPath) {
	if (unixPath.substr(0, 2) == "$(") {
		size_t pos1,pos2;
		if ((pos1 = unixPath.find_first_of("(")) != string::npos) {
			pos2 = unixPath.find_first_of(")");
			unixPath.replace(pos1, pos2 - pos1 + 1, "CDSROOT/../..");
		}
	}
	
	if (unixPath.substr(0, 1) == "$") {
		size_t pos1,pos2;
		if ((pos1 = unixPath.find_first_of("$")) != string::npos) {
			pos2 = unixPath.find_first_of("/");
			unixPath.replace(pos1, pos2 - pos1, evalEnvString(unixPath.substr(pos1, pos2)));
		}
	}
	
	vector<string> ItempStrList = split(unixPath, "/");
	string ItempStr = "";
	
	if (unixPath.substr(0, 1) == "/") {
		for(unsigned int i = 0; i < ItempStrList.size(); i++) ItempStr = ItempStr +  "/" + evalEnvString(ItempStrList[i]);
        	return ItempStr;
	}
		//This Code is not written well-left unchanged due to legacy but risky
		/*
		//Suggestion
		//FROM:
		 * int i = 0;
		 * ItempStr = evalEnvString(ItempStrList[i++]);
		 * for (i; i < ItempStrList.size(); i++) ItempStr = ItempStr +  "/" +  evalEnvString(ItempStrList[i]);
		 * return ItempStr;
		// TO:
		 * ItempStr = evalEnvString(ItempStrList[0]);
		 * for (int i = 1; i < ItempStrList.size(); i++){
		 * 		ItempStr = ItempStr +  "/" +  evalEnvString(ItempStrList[i]);
		 * 	}
		 * 	return ItempStr;
		 **************************************
		 Temp Fix for remove of comment is to remove i after in for loop it does nothing for(i;
		 also changed int to unsigned int - to remove warning
		 **************************************/
		unsigned int i = 0;
        ItempStr = evalEnvString(ItempStrList[i++]);
        for ( ; i < ItempStrList.size(); i++) ItempStr = ItempStr +  "/" +  evalEnvString(ItempStrList[i]);
        return ItempStr;
        //End of Code Suggestion
}

string fixCdsLibPath(string Icdslib, string cdsLibPath) {
	string cdsLibPathFix = fixUnixPath(cdsLibPath);
	if (cdsLibPathFix.substr(0, 1) != "/") {
	        string IcdslibFix = fixUnixPath(Icdslib);
        	size_t pos1;
        	if ((pos1 = IcdslibFix.find_last_of("/")) != string::npos) {
        		IcdslibFix.replace(pos1, IcdslibFix.size() - pos1, ("/" + cdsLibPathFix));
        	}
		return IcdslibFix;
	}
	return cdsLibPathFix;
	
}

void cdsLibDebug(string Icdslib, map<string, string> &IresultMap) {
	ifstream Icdslibfile(Icdslib.c_str());
	string line;
	int lineNumber=0;
	if (Icdslibfile) {
		while (getline(Icdslibfile, line)) {
			lineNumber++;
			vector<string> InewlineVec = splitWS(line);
			if (strncmp(line.c_str(), "INCLUDE", 7) == 0
					|| strncmp(line.c_str(), "SOFTINCLUDE", 11) == 0) {				
				cdsLibDebug(fixCdsLibPath(Icdslib, InewlineVec[1]), IresultMap);
			}
			if (strncmp(line.c_str(), "DEFINE", 6) == 0
					|| strncmp(line.c_str(), "SOFTDEFINE", 10) == 0) {
				if(InewlineVec.size()==3) {
					IresultMap[InewlineVec[1]] = fixCdsLibPath(Icdslib, InewlineVec[2]);
				} else {
					cout << "-W- "  << InewlineVec[0] << " must have 2 arguments, skipping. ( line : " << lineNumber << " " << Icdslib << " )" << endl;
				}
			}
			if (strncmp(line.c_str(), "UNDEFINE", 8) == 0) {
				string ItempStr = InewlineVec[1];
				if (IresultMap.count(ItempStr) == 0) {
					IresultMap.erase(ItempStr);
				}
			}
		}
		Icdslibfile.close();
	}
}

int skipDesign(oaDesign* design, string toExcludeNums) {
	if (toExcludeNums.size() == 0) {
		cout << "-I- size of toExcludeNums string is empty!" << endl;
		return 0;
	}
	oaString libPath, libName, cellName;
	oaScalarName libNameS, cellNameS;
	design->getLibName(libNameS);
	design->getCellName(cellNameS);
	libNameS.get(libName);
	cellNameS.get(cellName);
	design->getLib()->getPath(libPath);
	if(!getenv("PROCESS") || !getenv("PROJECT")) {
		cout << "-I- PROCESS or PROJECT not defind!" << endl;
		return 0;
	}
	vector<string> vaultarr = split(string(libPath), "/");

	map<int, bool> flags;
	for(unsigned int i = 0; i < toExcludeNums.size(); i++) flags[toExcludeNums.at(i)] = true;

	if (flags['a'] && vaultarr.size() < 3) return 0;
	if (flags['b'] && vaultarr[4].compare("add") == 0 && strncmp(vaultarr[1].c_str(), "ip", 2) == 0) return 0;
	if (flags['c'] && vaultarr[2].compare(string(getenv("PROCESS"))) == 0) return 0;
	if (flags['d'] && vaultarr[2].compare("site") == 0) return 0;
	if (flags['e'] && (vaultarr[1].compare("cad") == 0 || vaultarr[0].compare("chipDesign") == 0)) return 0;
	if (flags['f'] && string(libName).compare("rtl_blocks") == 0) return 0;
	if (flags['g'] && string(libName).compare(string(getenv("PROJECT")) + "_rtl_blocks") == 0) return 0;
	if (flags['h'] && (string(libName).find(getenv("PROCESS")) != string::npos || strncmp(string(libName).c_str(), "cmos22fdsoi", 11) == 0)) return 0;
	if (flags['i'] && string(libName).compare("generic") == 0) return 0;

	return 1;
}

void cdsLibListOpenLibs(string cdslib, map<string, string> &IlibPathMap) {
	try {
		cdsLibDebug(cdslib.c_str(), IlibPathMap);
		for (map<string, string>::iterator vI = IlibPathMap.begin(); vI != IlibPathMap.end();
				vI++) {
			oaDesignInit();
			oaNativeNS oaNs;
			oaScalarName libNameS(oaNs, vI->first.c_str());
			oaLib *lib;
			if (oaLib::exists(IlibPathMap[vI->first].c_str()) && !(lib = oaLib::find(libNameS))) {
				lib = oaLib::open(libNameS, IlibPathMap[vI->first].c_str());
			}
		}
	} catch (oaCompatibilityError &ex) {
		//handleFBCError(ex);
		exit(1);

	} catch (oaException &excp) {
		cout << "ERROR: " << excp.getMsg() << endl;
		exit(1);
	}
}

void initOpenLibsList(string cdsLibPath, map<string, string> &IlibPathMap, char *usage) {
	char cwd[MAXPATHLEN];
	if (cdsLibPath == "") {
		getcwd(cwd, MAXPATHLEN);
		sprintf(cwd, "%s/cds.lib", cwd);
	} else {
		sprintf(cwd, "%s", cdsLibPath.c_str());
	}

	ifstream Icdslibfile(cwd);
	if (!Icdslibfile) {
		fprintf(stderr, "-E- %s no such file.\n%s", cwd, usage);
		exit(1);
	}
	Icdslibfile.close();
	cdsLibListOpenLibs(cwd, IlibPathMap);
}

oaDesign * spOpenDesign(string libname, string cellname, string viewname, oaChar mode, bool isSymbol) {
	try {
		oaNativeNS oaNs;
		oaScalarName libNameS(oaNs, libname.c_str());
		oaScalarName cellNameS(oaNs, cellname.c_str());

		if( !isSymbol ) {
			if (strncmp(viewname.c_str(), "symbol", 6) == 0) viewname = "schematic";
			if (strncmp(viewname.c_str(), "abstract", 8) == 0) viewname = "layout";
		}

		oaScalarName viewNameS(oaNs, viewname.c_str());

		if (!oaDesign::exists(libNameS, cellNameS, viewNameS)) {
			viewNameS.init(oaNs, "cmos_sch");
			if (!oaDesign::exists(libNameS, cellNameS, viewNameS)) {
				viewNameS.init(oaNs, "symbol");
				if (!oaDesign::exists(libNameS, cellNameS, viewNameS)) {
					return NULL;
				}
			}
		}

		return oaDesign::open(libNameS, cellNameS, viewNameS, mode);

	} catch (oaCompatibilityError &ex) {
		//handleFBCError(ex);
		exit(1);

	} catch (oaException &excp) {
		cout << "ERROR: " << excp.getMsg() << endl;
		exit(1);
	}
}

void getHierTreeCB(oaDesign *design, map<oaDesign *, bool> &IcellMap, oaObjectArray &IcellsArray, int depth) {

	try {

		if (IcellMap[design] == true) return;
		IcellMap[design] = true;

		oaNativeNS oaNs;
		oaString cellName;
		design->getCellName(oaNs, cellName);
		if (strchr(string(cellName).c_str(), '#'))
			return;
		oaBlock *blk = design->getTopBlock();
		if (! blk->isValid()) return;

		oaString instLibName, instCellName, instName, instViewName;
		oaIter<oaInstHeader> instHeaderIter(blk->getInstHeaders());
		while (oaInstHeader *inst = instHeaderIter.getNext()) {
			depth--;
			inst->getCellName(oaNs, instCellName);
			inst->getLibName(oaNs, instLibName);
			inst->getViewName(oaNs, instViewName);
			oaDesign *design1 = spOpenDesign(string(instLibName), string(instCellName), string(instViewName), 'r');
			if (design1 != NULL && depth >= 0) {
				getHierTreeCB(design1, IcellMap, IcellsArray, depth);
			}
			depth++;
		}

		IcellsArray.append(design);


	} catch (oaCompatibilityError &ex) {
		//handleFBCError(ex);
		exit(1);

	} catch (oaException &excp) {
		cout << "ERROR: " << excp.getMsg() << endl;
		exit(1);
	}
}

int getHierTree(map<char, string> options, oaObjectArray &IcellsArray, int depth) {
	
	map<oaDesign *, bool> IcellMap;

	oaDesignInit();
	oaDesign *design = spOpenDesign(options['l'], options['c'], options['v'], 'r');

	if (design != NULL) {
		getHierTreeCB(design, IcellMap, IcellsArray, depth);
	}
	return 0;
}

void getHierInstancesRec(oaDesign *design, oaObjectArray &cellsArray, map<string, string> &instpathCellMap, string &currHierPath, int depth) {

	try {
		oaNativeNS oaNs;
		oaString cellName;
		design->getCellName(oaNs, cellName);
		if (strchr(string(cellName).c_str(), '#')) return;
		oaBlock *blk = design->getTopBlock();
		if (! blk->isValid()) return;

		oaString instLibName, instCellName, instName, instViewName;
        oaIter<oaInst> instIter(blk->getInsts());
        while (oaInst *inst = instIter.getNext()) {
			depth--;
            oaInstHeader* instHdr = inst->getHeader();
            instHdr->getCellName(oaNs, instCellName);
			instHdr->getLibName(oaNs, instLibName);
			instHdr->getViewName(oaNs, instViewName);
			inst->getName(oaNs, instName);
            string instPath = currHierPath + "/" + string(instName);
            instpathCellMap[instPath] = string(instCellName);
			oaDesign *instDesign = spOpenDesign(string(instLibName), string(instCellName), string(instViewName), 'r' );
			if (instDesign != NULL && depth >= 0) {
				getHierInstancesRec(instDesign, cellsArray, instpathCellMap, instPath, depth);
			}
			depth++;
		}

		cellsArray.append(design);
	} catch (oaCompatibilityError &ex) {
		exit(1);
	} catch (oaException &excp) {
		cout << "ERROR: " << excp.getMsg() << endl;
		exit(1);
	}
}

int getHierInstances(map<char, string> options, map<string, string> &instpathCellMap, int depth) {

	oaObjectArray cellsArray;
    string currHierPath = "";
	oaDesignInit();
	oaDesign *design = spOpenDesign(options['l'], options['c'], options['v'], 'r');

	if (design != NULL) {
		getHierInstancesRec(design, cellsArray, instpathCellMap, currHierPath, depth);
	} else {
        cellsArray.append(design);
    }
	spCloseDesign(cellsArray);

	return 0;
}

void spCloseDesign(oaObjectArray &IcellsArray) {
	oaDesign *design;
	oaNativeNS oaNs;
	for (oaUInt4 i = 0; i < IcellsArray.getNumElements(); i++) {
		oaObject *obj = IcellsArray[i];
		design = (oaDesign*) obj;
		if(design) design->close();
	}
	oaIter<oaLib> nIter(oaLib::getOpenLibs());
	while (oaLib *lib = nIter.getNext()) {
		if(lib->isWritable()) lib->close();
	}
}
