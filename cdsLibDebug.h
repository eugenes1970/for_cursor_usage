/*
 * cdsLibDebug.h
 *
 *  Created on: Apr 27, 2015
 *      Author: ilias
 */

#ifndef CDSLIBDEBUG_H_
#define CDSLIBDEBUG_H_

#include <iostream>
#include <vector>
#include <list>
#include <map>
#include <dirent.h>
#include <stdlib.h>
#include <errno.h>
#include <regex.h>
#include <sys/types.h>
#include <sys/inotify.h>
#include "oaDesignDB.h"
//#include "../common/commonTechObserver.h"
//#include "../common/commonLibDefListObserver.h"
//#include "../common/commonFunctions.h"
#include "globfunction.h"

//using namespace std;

int spgetopt(int argnum, char **arguments, std::map<char, std::string> &options, char *usage);
std::string evalEnvString(std::string envString);
std::string fixUnixPath(std::string unixPath);
std::string fixCdsLibPath(std::string Icdslib, std::string cdsLibPath);
void cdsLibDebug(std::string Icdslib, std::map<std::string, std::string> &IresultMap);
int skipDesign(OpenAccess_4::oaDesign* design, std::string toExcludeNums);
void cdsLibListOpenLibs(std::string cdslib, std::map<std::string, std::string> &IlibPathMap);
void initOpenLibsList(std::string cdsLibPath, std::map<std::string, std::string> &IlibPathMap, char *usage);
OpenAccess_4::oaDesign* spOpenDesign(std::string libname, std::string cellname, std::string viewname, OpenAccess_4::oaChar mode, bool isSymbol = false);

void getHierTreeCB(OpenAccess_4::oaDesign *design, std::map<OpenAccess_4::oaDesign *, bool> &IcellMap, OpenAccess_4::oaObjectArray &IcellsArray, int depth);
int  getHierTree(std::map<char, std::string> options, OpenAccess_4::oaObjectArray &IcellsArray, int depth = 32);

void getHierInstancesRec(OpenAccess_4::oaDesign *design, OpenAccess_4::oaObjectArray &cellsArray, std::map<std::string, std::string> &instpathCellMap, std::string &currHier, int depth);
int  getHierInstances(std::map<char, std::string> options, std::map<std::string, std::string> &instpathCellMap, int depth = 32);


void spCloseDesign(OpenAccess_4::oaObjectArray &IcellsArray);

#endif /* CDSLIBDEBUG_H_ */
