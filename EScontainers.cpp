/*
 * EScontainers.cpp
 *
 * Program that builds a library path map and uses PWD (and related env) for
 * container insert/remove operations (e.g. OpenAccess design flow).
 * Use --action insert to add cells to top level, --action remove to remove them.
 */

#include <iostream>

#include "cdsLibDebug.h"

#include <oaDesignDB.h>

#include "globfunction.h"

#include "commonFunctions.h"

#include <getopt.h>

#include <map>

#include <fstream>

#include <streambuf>

#include <string>

#include <sstream>

using namespace oa;

using namespace std;

enum Action { ActionNone, ActionInsert, ActionRemove };

/**
 * Exception thrown when a required environment variable is not set.
 * what() returns the name of the missing variable.
 */
class MissingEnvException : public exception {

    const char* missingEnvVar;

public:

    MissingEnvException(const char* missingEnvVar) : missingEnvVar(missingEnvVar) {}

    virtual const char* what() const noexcept { return missingEnvVar; }

};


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

/**
 * Returns the value of environment variable envName as a string.
 */
string getenvString(const char* envName) {

    const char* envVal = getenv(envName);

    if (!envVal) {

        throw MissingEnvException(envName);

    }

    return envVal;

}

void Usage(const char *argv0) {

  cerr << "Insert or remove cells at top level." << endl;

  cerr << "usage: " << argv0 << " --action insert|remove [-h/--help] -p/--cdsPath <path> -c/--cells <cell1,cell2,...> -l/--library <lib> -t/--top_cell <top> -v/--view <view>" << endl;

  cerr << "  --action insert|remove   insert cells into or remove cells from top level (required)" << endl;

  cerr << "  -p, --cdsPath            path to cds.lib (default: $PWD/cds.lib)" << endl;

  cerr << "  -c, --cells              comma-separated list of cell names" << endl;

  cerr << "  -l, --library            library name" << endl;

  cerr << "  -t, --top_cell           top cell name" << endl;

  cerr << "  -v, --view               view name (e.g. layout)" << endl;

}

oaDesign * eugOpenDesign(const string libname, const string cellname, const string viewname, oaChar mode) {

	try {

		oaNativeNS oaNs;

		oaScalarName libNameS(oaNs, libname.c_str());

		oaScalarName cellNameS(oaNs, cellname.c_str());

		oaScalarName viewNameS(oaNs, viewname.c_str());

		return oaDesign::open(libNameS, cellNameS, viewNameS, mode);

	} catch (oaCompatibilityError &ex) {

		exit(1);

	} catch (oaException &excp) {

		cout << "ERROR: " << excp.getMsg() << endl;

		exit(1);

	}

}

string getFileName(const string& s) {

   char sep = '/';

   size_t i = s.rfind(sep, s.length());

   if (i != string::npos) {

      return s.substr(i+1, s.length() - i);

   }

   return "";

}

/**
 * Insert one cell as instance into top_block. Returns 0 on success, 1 if instance
 * already exists (caller should set ret and break).
 */
static int doInsertCell(oaBlock *top_block, const string &library, const string &containerName,

                        const string &view, const string &top_cell, oaNativeNS &oaNs) {

	cout << "-I- inserting cell: " << containerName << endl;

	oaScalarName containerOaName(oaNs, containerName.c_str());

	oaInst *inst = oaInst::find(top_block, containerOaName);

	if (inst != nullptr) {

		cerr << "-W- instance already exists in design: " << containerName << endl;

		return 1;

	}

	oaDesign *container = eugOpenDesign(library, containerName, view, 'r');

	oaScalarInst *inst1 = oaScalarInst::create(top_block, container, containerOaName, { 0, 0 });

	if (inst1)

		cout << "cell:" << containerName << " inserted into: " << top_cell << " .... " << endl;

	else

		cerr << "can not instantiate cell:" << containerName << " into: " << top_cell << " .... " << endl;

	return 0;

}

/**
 * Remove one cell instance from top_block. Verifies removal after destroy.
 * Returns: 0 = removed and verified, 1 = instance did not exist, 2 = still present after destroy.
 */
static int doRemoveCell(oaBlock *top_block, const string &containerName,

                         const string &top_cell, oaNativeNS &oaNs) {

	cout << "-I- removing cell: " << containerName << endl;

	oaScalarName containerOaName(oaNs, containerName.c_str());

	oaInst *inst = oaInst::find(top_block, containerOaName);

	if (inst == nullptr) {

		cerr << "-W- instance does not exist in design: " << containerName << endl;

		return 1;

	}

	inst->destroy();

	inst = oaInst::find(top_block, containerOaName);

	if (inst != nullptr) {

		cerr << "-E- instance still present after destroy: " << containerName << endl;

		return 2;

	}

	cout << "cell:" << containerName << " removed from: " << top_cell << " .... " << endl;

	return 0;

}

int main(int argc, char *argv[]) {

	if (argc <= 1) {

		Usage(argv[0]);

		return 1;

	}

	map<string, string> libPathMap;

	string cdsPath = "";

	string library;

	string cells_list;

	string view;

	string top_cell;

	Action action = ActionNone;

	int c;

	static struct option long_options[] = {

		{"help",      no_argument,       0, 'h'},

		{"cdsPath",   required_argument, 0, 'p'},

		{"cells",     required_argument, 0, 'c'},

		{"library",   required_argument, 0, 'l'},

		{"top_cell",  required_argument, 0, 't'},

		{"view",      required_argument, 0, 'v'},

		{"action",    required_argument, 0, 'a'},

		{0, 0, 0, 0}

	};

	int option_index = 0;

	while ((c = getopt_long(argc, argv, "p:c:l:v:t:a:h", long_options, &option_index)) != -1) {

		switch (c) {

			case 0:

				if (long_options[option_index].flag != 0)

					break;

				printf("option %s", long_options[option_index].name);

				if (optarg)

					printf(" with arg %s", optarg);

				printf("\n");

				break;

			case 'h':

				Usage(argv[0]);

				return 0;

			case 'p':

				cdsPath = string(optarg);

				break;

			case 'l':

				library = string(optarg);

				break;

			case 'c':

				cells_list = string(optarg);

				break;

			case 'v':

				view = string(optarg);

				break;

			case 't':

				top_cell = string(optarg);

				break;

			case 'a':

				if (string(optarg) == "insert")

					action = ActionInsert;

				else if (string(optarg) == "remove")

					action = ActionRemove;

				else {

					cerr << "-E- --action must be 'insert' or 'remove', got: " << optarg << endl;

					return 1;

				}

				break;

			case '?':

				break;

		}

	}

	if (action == ActionNone) {

		cerr << "-E- --action insert|remove is required" << endl;

		Usage(argv[0]);

		return 1;

	}

	string wsArea = getenvString("PWD");

	string logFile = wsArea + "/" + getFileName(string(argv[0])) + ".log";

	ofstream log(logFile, ios::trunc);

	auto* cout_orig = cout.rdbuf();

	auto* cerr_orig = cerr.rdbuf();

	TeeBuf cout_tee(cout_orig, log.rdbuf());

	TeeBuf cerr_tee(cerr_orig, log.rdbuf());

	cout.rdbuf(&cout_tee);

	cerr.rdbuf(&cerr_tee);

	int ret = 0;

	oaDesignInit();

	if (cdsPath == "")

		cdsPath = wsArea + "/cds.lib";

	cout << "-I- action: " << (action == ActionInsert ? "insert" : "remove") << endl;

	cout << "-I- cdsPath: " << cdsPath << endl;

	cout << "-I- library: " << library << " top_cell: " << top_cell << " view: " << view << endl;

	cout << "-I- cells: " << cells_list << endl;

	initOpenLibsList(cdsPath, libPathMap, const_cast<char*>(""));

	oaDesign *top_level = eugOpenDesign(library, top_cell, view, 'a');

	oaBlock  *top_block = top_level->getTopBlock();

	cerr << "design opened in lib:" << library << " top_cell: " << top_cell << endl;

	oaNativeNS oaNs;

	istringstream iss(cells_list);

	string containerName;

	while (getline(iss, containerName, ',')) {

		if (action == ActionInsert) {

			if (doInsertCell(top_block, library, containerName, view, top_cell, oaNs) != 0) {

				ret = 1;

				break;

			}

		}

		if (action == ActionRemove) {

			if (doRemoveCell(top_block, containerName, top_cell, oaNs) != 0) {

				ret = 1;

				break;

			}

		}
	}

	top_level->save();

	top_level->close();

	cout << "see logfile " << logFile << endl;

	cout << "Finished..." << endl;

	cout.rdbuf(cout_orig);

	cerr.rdbuf(cerr_orig);

	return ret;

}
