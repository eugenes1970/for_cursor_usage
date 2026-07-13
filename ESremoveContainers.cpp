/*
 * removeContainers.cpp
 *
 * Program that builds a library path map and uses WSAREA (and related env) for
 * container/remove operations (e.g. OpenAccess design flow).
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
 * @param envName Name of the environment variable (e.g. "WSAREA").
 * @return Value of the variable as string.
 * @throws MissingEnvException if the variable is not set.
 */
string getenvString(const char* envName) {
    const char* envVal = getenv(envName);
    if (!envVal) {
        throw MissingEnvException(envName);
    }
    return envVal;
}

void
Usage(const char *argv0)
{
  cerr << "removes cells from top level" << endl;
  cerr << "usage: " << argv0 << " [-h/--help] -p/--cdsPath path to cds.lib  [-c/--remove_cells list of cells, separated by ,] [-l/--library library] [-t/--top_cell list of cells, separated by ,] [-v/--view view]" << endl;
}

oaDesign * eugOpenDesign(const string libname, const string cellname, const string viewname, oaChar mode) {
	try {

		oaNativeNS oaNs;
		oaScalarName libNameS(oaNs, libname.c_str());
		oaScalarName cellNameS(oaNs, cellname.c_str());
		oaScalarName viewNameS(oaNs, viewname.c_str());

		return oaDesign::open(libNameS, cellNameS, viewNameS, mode);

	} catch (oaCompatibilityError &ex) {
		//handleFBCError(ex);
		exit(1);

	} catch (oaException &excp) {
		cout << "ERROR: " << excp.getMsg() << endl;
		exit(1);
	}
}

//**************************************************************
//getFileName
//**************************************************************

string getFileName(const string& s) {

   char sep = '/';

   size_t i = s.rfind(sep, s.length());
   if (i != string::npos) {
      return(s.substr(i+1, s.length() - i));
   }

   return("");
}

/**
 * Entry point: initializes lib path map and resolves WSAREA; removes
 * specified instances from the top-level design.
 * @return 0 on success; may throw MissingEnvException if WSAREA is unset.
 */
int main(int argc, char *argv[]) {

	if (argc <= 1) {
		Usage(argv[0]);
		return 1;
	}

	map<string, string> libPathMap;

	string 					cdsPath = "";
	string 					library;
	string                  remove_cells;
	string                  view;
	string                  top_cell;
	int    c;

	while (1) {

		 static struct option long_options[] = {

			{"help",    no_argument,       0, 'h'},
			{"cdsPath", required_argument, 0, 'p'},
			{"remove_cells"   , required_argument, 0, 'c'},
			{"library", required_argument, 0, 'l'},
			{"top_cell", required_argument, 0, 't'},
			{"view"   , required_argument, 0, 'v'},

			{0, 0, 0, 0}
		 };

		/* getopt_long stores the option index here. */
		int option_index = 0;

		c = getopt_long (argc, argv, "p:c:l:v:t:h",
								long_options, &option_index);

		/* Detect the end of the options. */
		if (c == -1)
			break;

		switch (c) {
			 case 0:
				/* If this option set a flag, do nothing else now. */
				if (long_options[option_index].flag != 0)
				  break;
				printf ("option %s", long_options[option_index].name);
				if (optarg)
				  printf (" with arg %s", optarg);
				printf ("\n");
				break;

			 case 'h':
				Usage(argv[0]);
				break;

			 case 'p':
				cdsPath = string(optarg);
				cout << "-I- cdsPath: " << cdsPath << endl;
				break;

			 case 'l':
				library = string(optarg);
				cout << "-I- library: " << library << endl;
				break;

			 case 'c':
				remove_cells = string(optarg);
				cout << "-I- cells to remove: " << remove_cells << endl;
				break;

			 case 'v':
				view = string(optarg);
				cout << "-I- view: " << view << endl;
				break;

			 case 't':
				top_cell = string(optarg);
				cout << "-I- top level: " << top_cell << endl;
				break;

			 case '?':
				/* getopt_long already printed an error message. */
				break;
		}

	}

	string wsArea = getenvString("WSAREA");

	string logFile = wsArea + "/" + getFileName(string(argv[0])) + ".log";

	ofstream log(logFile , ios::trunc);

	auto* cout_orig = cout.rdbuf();
    auto* cerr_orig = cerr.rdbuf();

    // Tee to terminal + file
    TeeBuf cout_tee(cout_orig, log.rdbuf());
    TeeBuf cerr_tee(cerr_orig, log.rdbuf());

    cout.rdbuf(&cout_tee);
    cerr.rdbuf(&cerr_tee);

	oaDesignInit();


	if (cdsPath == "") {

		cdsPath = wsArea + "/cds.lib";
	}

	cout << "-I- using cdsPath: " << cdsPath << endl;

	initOpenLibsList(cdsPath, libPathMap, const_cast<char*>(""));

	oaDesign *top_level = eugOpenDesign(library, top_cell, view, 'a');
	oaBlock  *top_block = top_level->getTopBlock();

	if (top_level) {

		cerr << "design opened in lib:" << library << " top_cell: " << top_cell << endl;
	}

	std::istringstream iss(remove_cells);

	std::string containerName;

	oaNativeNS oaNs;

	while (std::getline(iss, containerName, ',')) {

		oaScalarName containerOaName(oaNs, containerName.c_str());

		cout << "-I- removing cell: " << containerName << endl;


		oaInst *inst = oaInst::find(top_block, containerOaName);

		if (inst == nullptr) {

			cerr << "-W- instance does not exist in design: " << containerName << endl;

			continue;
		}

		inst->destroy();

		cout << "cell:" << containerName << " removed from: " << top_cell << " .... " << endl;

	}

	top_level->save();
	top_level->close();

	cout << "see logfile " << logFile << endl;
	cout << "Finished..." << endl;

	cout.rdbuf(cout_orig);
    cerr.rdbuf(cerr_orig);

	return 0;
}
