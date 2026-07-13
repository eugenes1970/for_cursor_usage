/*
 * globfunction.h
 *
 *  Created on: Apr 22, 2015
 *      Author: ilias
 */

#ifndef GLOBFUNCTION_H_
#define GLOBFUNCTION_H_

#include <fstream>
#include <iostream>
#include <vector>
#include <cstring>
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
#include "cdsLibDebug.h"

bool isExcluded(oa::oaString libPath, oa::oaString libName,  bool toExcludeRTL = true );
std::vector<std::string> split(std::string str, const char *delimiter);
std::vector<std::string> splitWS(std::string str);
unsigned long strhash(unsigned char *str);

std::string getLatestCheckinUser(std::string libName, std::string cellName, std::string viewName);

void splitcontent(std::string line, std::map<std::string, std::string> &strmap);

std::map<std::string, std::string> readcontent(std::string contentfile);

void sumbitLib(std::map<char, std::string> options, oa::oaObjectArray* IcellsArray, FILE ** fp);
void submitLibCell(std::map<char, std::string> options, oa::oaObjectArray &IcellsArray, FILE **fp);
void submitCell(std::map<char, std::string> options, oa::oaObjectArray &IcellsArray, FILE **fp);
std::map<std::string, std::string> setInheritMap(oa::oaObjectArray &IcellsArray);
std::vector<std::string> getParseTechFile(std::string fileName);

namespace MTDK {
/**
 * Check whether a fillgen cell is instantiated
 *
 * Methodologically, an instance inside cell <cellname> is considered fillgen if its master name is <cellname>_fillgen
 */
bool isFillgenInstantiated(const oa::oaDesign* design);
}

/**
 * Class Debug
 *
 * Ported from submit Check to ensure safe retrieval of get_env_var 28 August 2018
 */
class Generic {
private:
public:
	//constructors and Destdructors
	Generic();
	~Generic();

	static std::string get_env_var( std::string const & key );

	template<typename T>
	static void print_contents(const std::vector<T>& v);
	template<typename T>
	static void print_contents(const std::vector<T>& v, const char * const separator);

	static std::string getLCVString(oa::oaString libName, oa::oaString cellName, oa::oaString viewName);
	static std::string getLCVString(std::string libName, std::string cellName, std::string viewName);

	static std::string getShiftedString(oa::oaString libName, oa::oaString cellName, oa::oaString viewName);
	static std::string getShiftedString(oa::oaString libName, oa::oaString cellName, oa::oaString viewName, std::string iMessage);
	static std::string getShiftedString(std::string libName, std::string cellName, std::string viewName);

	static std::string getDescrLCIString(oa::oaString libName, oa::oaString cellName, oa::oaString viewName);
	static std::string getDescrLCIString(std::string libName, std::string cellName, std::string viewName);

	static std::string getMessage(std::string errorId, oa::oaString libName, oa::oaString cellName, oa::oaString viewName);
	static std::string getMessage(std::string errorId, std::string libName, std::string cellName, std::string viewName);
};

#endif /* GLOBFUNCTION_H_ */
