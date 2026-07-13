#include "globfunction.h"

using namespace std;
using namespace oa;

char* usage="-I- Usage: SPcdsLibDebug [-d <cdslibPath>]\n";

#include "cdsLibDebug.h"

int main(int argc, char   *argv[]) {
	if (argc > 3) {fprintf (stderr, "-E- no arguments.\n%s", usage); exit(1);} 
	if (argc == 2) {fprintf (stderr, "-E- missing arguments.\n%s", usage); exit(1);} 
	if (argc > 1 && strcmp(argv[1], "-d") != 0) {fprintf (stderr, "-E- argument 1 should be -d.\n%s", usage); exit(1);} 
	char cwd[128];
	if(argc == 1) {
		getcwd(cwd, 128);
		sprintf(cwd, "%s/cds.lib",cwd);
	} else {
		realpath(argv[2], cwd);		
	}
	ifstream Icdslibfile(cwd);
	if (! Icdslibfile) {fprintf (stderr, "-E- %s no such file.\n%s", cwd, usage); exit(1);}
	Icdslibfile.close();
	map<string, string> IlibPathMap;
        cdsLibDebug(cwd, IlibPathMap);
        for (map<string, string>::iterator vI = IlibPathMap.begin(); vI != IlibPathMap.end(); vI++) {
		if (strchr(vI->first.c_str(), '#')) continue;
        	oaDesignInit();
                oaNativeNS  oaNs;
        	oaScalarName    libNameS(oaNs, vI->first.c_str());
		oaLib *lib;
        	if (oaLib::exists(IlibPathMap[vI->first].c_str()) && !(lib = oaLib::find(libNameS))) {
        		cout << vI->first << " " << IlibPathMap[vI->first] << endl;
        	}	
        }
	
    	return 0;
}

