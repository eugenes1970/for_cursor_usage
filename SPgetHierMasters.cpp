#include "globfunction.h"

using namespace std;
using namespace oa;

char *usage = "-I- Usage: SPgetHierMasters -l <libName> -c <cellName> -v <viewName> [-d <cdslibPath>] [-D depth]\n";

#include "cdsLibDebug.h"

int main(int argc, char   *argv[]) {
	
	map<char, string> options;
	int spopt = spgetopt(argc, argv, options, usage);
	map<string, string> IlibPathMap;	
	initOpenLibsList(options['d'], IlibPathMap, usage);
	
	oaObjectArray IcellsArray;
	if (options['D'] != "") {
		getHierTree(options, IcellsArray, atoi(options['D'].c_str()));
	} else {
		getHierTree(options, IcellsArray);
	}
	oaNativeNS  oaNs;
	oaString libPath, cellName, viewName;
	oaScalarName cellNameS, viewNameS;
	oaDesign *design;	 
	for (oaUInt4 i = 0; i < IcellsArray.getNumElements(); i++) {
		oaObject *obj = IcellsArray[i];
		design = (oaDesign*) obj;
		//if (!skipDesign(design, "fg")) continue;
		design->getCellName(cellNameS);
		design->getViewName(viewNameS);
		cellNameS.get(cellName);
		viewNameS.get(viewName);
		oaLib *lib = design->getLib();
		lib->getFullPath(libPath);
		cout << libPath << "/" << cellName << "/" << viewName << endl;
	}
	spCloseDesign(IcellsArray);
	
    	return 0;
}

