#include "globfunction.h"

using namespace std;
using namespace oa;

char *usage = "-I- Usage: getHierInstances -l <libName> -c <cellName> -v <viewName> [-d <cdslibPath>] [-D depth]\n";

#include "cdsLibDebug.h"

int main(int argc, char   *argv[]) {
	
	map<char, string> options;
	int spopt = spgetopt(argc, argv, options, usage);
    int depth = 32;
	map<string, string> libPathMap;	
    map<string, string> instpathCellMap;

	initOpenLibsList(options['d'], libPathMap, usage);

	if (options['D'] != "") {
		depth = atoi(options['D'].c_str());
    }

    getHierInstances(options, instpathCellMap, depth);
	
    map<string, string>::iterator it;
    for (it=instpathCellMap.begin(); it != instpathCellMap.end(); it++) {
        cout << it->first << " " << it->second << endl;
    }

    return 0;
}

