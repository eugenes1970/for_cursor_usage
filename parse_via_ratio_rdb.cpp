/*
 * parse_via_ratio_rdb.cpp
 *
 * Parse Calibre via_ratio.rdb; keys are rule_* names.
 * Polygon vertices are integer DBU as in the file (uu2dbu is not applied to coords).
 * Options: -r/--rdb (required), -v/--verbose (RDB polygon debug in log).
 * Log: WSAREA/<progname>.log (tee).
 * Uses OpenAccess to open via container (mimic SKILL dbOpenCellViewByType).
 *
 * CDS layer/purpose for via rectangles: resolveCdsViaVirLpp() resolves layerNum from the
 * design tech using viaVir as the CDS layer name (oaLayer::find), and purposeNum from the
 * tech's "drawing" purpose (oaPurpose::find).
 *
 * Build with OA: e.g. link cdsLibDebug.cpp, oaDesignDB; see insertContainer.cpp.
 */

#include <cstdio>
#include <cstdlib>
#include <getopt.h>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <sstream>
#include <streambuf>
#include <string>
#include <vector>

#include "cdsLibDebug.h"
#include <oaDesignDB.h>
#include <oaView.h>

using namespace std;
using namespace oa;


////////////////////////////////////////////////
//// eugOpenDesign — same pattern as insertContainer.cpp; returns NULL on error
////////////////////////////////////////////////
static oaDesign *
eugOpenDesign(const string &libname, const string &cellname, const string &viewname, oaChar mode)
{
	try {

		oaNativeNS oaNs;
		oaScalarName libNameS(oaNs, libname.c_str());
		oaScalarName cellNameS(oaNs, cellname.c_str());
		oaScalarName viewNameS(oaNs, viewname.c_str());
		oaDesign* result = oaDesign::open(libNameS, cellNameS, viewNameS, mode);
		return result;

	} catch (oaCompatibilityError &ex) {
		cerr << " >>> OACOMP: " << ex.getMsg() << endl;
		return NULL;
	} catch (oaException &excp) {
		cerr << " >>> " << excp.getMsg() << endl;
		return NULL;
	}
}


////////////////////////////////////////////////
//// doInsertCell — insert one cell as instance into top_block (from EScontainers.cpp pattern)
//// Returns 0 on success; 1 if duplicate instance, null top_block, or reference open fails.
////////////////////////////////////////////////
/**
 * Insert one cell as instance into top_block. Returns 0 on success; 1 if instance
 * already exists, top_block is null, or reference design cannot be opened (caller sets ret and breaks).
 */
static int
doInsertCell(oaBlock *top_block, const string &library, const string &containerName,
	     const string &view, const string &top_cell, oaNativeNS &oaNs)
{

	cout << "-I- inserting cell: " << containerName << endl;

	if (!top_block) {
		cerr << "-E- doInsertCell: top_block is null" << endl;
		return 1;
	}

	oaScalarName containerOaName(oaNs, containerName.c_str());

	oaInst *inst = oaInst::find(top_block, containerOaName);

	if (inst != nullptr) {

		cerr << "-W- instance already exists in design: " << containerName << endl;

		return 1;

	}

	oaDesign *container = eugOpenDesign(library, containerName, view, 'r');
	if (!container) {
		cerr << "-E- doInsertCell: cannot open reference design " << containerName << endl;
		return 1;
	}

	oaScalarInst *inst1 = oaScalarInst::create(top_block, container, containerOaName, { 0, 0 });

	if (inst1)

		cout << "cell:" << containerName << " inserted into: " << top_cell << " .... " << endl;

	else

		cerr << "can not instantiate cell:" << containerName << " into: " << top_cell << " .... " << endl;

	return 0;

}


////////////////////////////////////////////////
//// TeeBuf — duplicate cout/cerr to log file
////////////////////////////////////////////////
struct TeeBuf : public streambuf {
	streambuf *a;
	streambuf *b;

	TeeBuf(streambuf *a_, streambuf *b_) {
		a = a_;
		b = b_;
	}

	int overflow(int ch) {
		if (ch == EOF)
			return !EOF;
		char c = (char)ch;
		if (a->sputc(c) == EOF)
			return EOF;
		if (b->sputc(c) == EOF)
			return EOF;
		return ch;
	}

	int sync() {
		if (a->pubsync() == 0 && b->pubsync() == 0)
			return 0;
		return -1;
	}
};


////////////////////////////////////////////////
//// trimLine
////////////////////////////////////////////////
static string
trimLine(string s)
{
	while (!s.empty() && (s.back() == '\r' || s.back() == '\n' || s.back() == ' ' || s.back() == '\t'))
		s.pop_back();

	size_t i = 0;
	while (i < s.size() && (s[i] == ' ' || s[i] == '\t'))
		i++;
	return s.substr(i);
}


////////////////////////////////////////////////
//// getProgBaseName — basename for log file name
////////////////////////////////////////////////
static string
getProgBaseName(const string &s)
{
	size_t i = s.rfind('/');
	if (i != string::npos)
		return s.substr(i + 1);
	return s;
}


////////////////////////////////////////////////
//// parseString — split by space or comma (like SKILL parseString)
////////////////////////////////////////////////
static void
parseString(const string &s, vector<string> &out)
{
	out.clear();
	if (s.empty())
		return;

	string t;
	for (size_t i = 0; i <= s.size(); i++) {
		char c = (i < s.size()) ? s[i] : ' ';
		if (c == ' ' || c == '\t' || c == ',') {
			if (!t.empty()) {
				out.push_back(t);
				t.clear();
			}
		} else
			t += c;
	}

	if (!t.empty())
		out.push_back(t);
}


////////////////////////////////////////////////
//// Polygon — one DRC polygon; vertex coords integer DBU (as in RDB file)
////////////////////////////////////////////////
struct Polygon {
	string cell;
	vector<pair<long long, long long> > vertices_dbu;
};

////////////////////////////////////////////////
//// RuleSection — one rule_* block
////////////////////////////////////////////////
struct RuleSection {
	int num_results;
	vector<string> comment_lines;
	vector<Polygon> polygons;

	RuleSection() {
		num_results = 0;
	}
};

////////////////////////////////////////////////
//// ViaRatioRdb — full file content
////////////////////////////////////////////////
struct ViaRatioRdb {
	string top_cell;
	int uu2dbu; /* from RDB first line; logged only — vertex coords stored as integer DBU */
	map<string, RuleSection> rules;

	ViaRatioRdb() {
		uu2dbu = 0;
	}
};

////////////////////////////////////////////////
//// rdbReadLine
////////////////////////////////////////////////
static bool
rdbReadLine(istream &in, string &line)
{
	if (!getline(in, line))
		return false;
	return true;
}


////////////////////////////////////////////////
//// parseRuleHeaderThreeInts — numResults numOrig numCommentLines
////////////////////////////////////////////////
static bool
parseRuleHeaderThreeInts(const string &line, int *a, int *b, int *c)
{
	if (sscanf(line.c_str(), "%d %d %d", a, b, c) != 3)
		return false;
	return true;
}


////////////////////////////////////////////////
//// parsePolyHeader — "p idx nvert"
////////////////////////////////////////////////
static bool
parsePolyHeader(const string &line, int *pidx, int *nvert)
{
	char t = 0;
	if (sscanf(line.c_str(), " %c %d %d", &t, pidx, nvert) != 3)
		return false;
	if (t != 'p' && t != 'P')
		return false;
	return true;
}


////////////////////////////////////////////////
//// parseCnLine — "CN <cell> ..."
////////////////////////////////////////////////
static string
parseCnLine(const string &line)
{
	istringstream iss(line);
	string tag;
	string cell;

	if (!(iss >> tag >> cell))
		return "";
	if (tag != "CN" && tag != "cn")
		return "";
	return cell;
}


////////////////////////////////////////////////
//// appendPolygonVertices — read nv (x,y) lines; values stored as DBU
////////////////////////////////////////////////
static bool
appendPolygonVertices(istream &in, Polygon *poly, int nv)
{
	string coord_line;
	int v;

	for (v = 0; v < nv; v++) {
		if (!rdbReadLine(in, coord_line))
			return false;
		coord_line = trimLine(coord_line);
		long long x = 0;
		long long y = 0;
		if (sscanf(coord_line.c_str(), "%lld %lld", &x, &y) != 2)
			return false;
		poly->vertices_dbu.push_back(make_pair(x, y));
	}
	return true;
}


////////////////////////////////////////////////
//// parseViaRatioRdb
////////////////////////////////////////////////
static bool
parseViaRatioRdb(istream &in, ViaRatioRdb *out)
{
	string line;
	string current_cell;
	string rule_name;
	string coord_line;
	int nOrig;
	int nComm;
	int r;
	int i;
	int pidx;
	int nv;
	bool abort_rule;
	bool ok;

	if (!rdbReadLine(in, line))
		return false;
	line = trimLine(line);
	{
		istringstream h(line);
		if (!(h >> out->top_cell >> out->uu2dbu)) {
			cerr << "-E- parseViaRatioRdb: bad first line" << endl;
			return false;
		}
	}

	current_cell = out->top_cell;

	while (rdbReadLine(in, line)) {
		line = trimLine(line);
		if (line.empty())
			continue;
		if (line.compare(0, 5, "rule_") != 0)
			continue;

		rule_name = line;
		RuleSection sec;

		if (!rdbReadLine(in, line))
			break;
		if (!parseRuleHeaderThreeInts(line, &sec.num_results, &nOrig, &nComm)) {
			cout << "-W- parseViaRatioRdb: skip rule " << rule_name << " (bad header)" << endl;
			continue;
		}

		for (i = 0; i < nComm; i++) {
			if (!rdbReadLine(in, line))
				return false;
			sec.comment_lines.push_back(trimLine(line));
		}

		abort_rule = false;

		for (r = 0; r < sec.num_results && !abort_rule; r++) {
			if (!rdbReadLine(in, line))
				break;
			line = trimLine(line);
			pidx = 0;
			nv = 0;
			if (!parsePolyHeader(line, &pidx, &nv) || nv <= 0) {
				abort_rule = true;
				break;
			}

			Polygon poly;
			if (!rdbReadLine(in, coord_line))
				break;
			coord_line = trimLine(coord_line);

			if (coord_line.size() >= 3 && coord_line[0] == 'C' && coord_line[1] == 'N') {
				string cn = parseCnLine(coord_line);
				if (!cn.empty())
					current_cell = cn;
				poly.cell = current_cell;
				ok = appendPolygonVertices(in, &poly, nv);
				if (!ok)
					abort_rule = true;
			} else {
				poly.cell = current_cell;
				long long x0 = 0;
				long long y0 = 0;
				if (sscanf(coord_line.c_str(), "%lld %lld", &x0, &y0) != 2) {
					abort_rule = true;
				} else {
					poly.vertices_dbu.push_back(make_pair(x0, y0));
					for (i = 1; i < nv && !abort_rule; i++) {
						if (!rdbReadLine(in, line)) {
							abort_rule = true;
							break;
						}
						line = trimLine(line);
						long long x = 0;
						long long y = 0;
						if (sscanf(line.c_str(), "%lld %lld", &x, &y) != 2) {
							abort_rule = true;
							break;
						}
						poly.vertices_dbu.push_back(make_pair(x, y));
					}
				}
			}
			if (!abort_rule)
				sec.polygons.push_back(poly);
		}

		(*out).rules[rule_name] = sec;

	}

	return true;
}


////////////////////////////////////////////////
//// debugPrintRulesPolygonsToLog
////////////////////////////////////////////////
static void
debugPrintRulesPolygonsToLog(const ViaRatioRdb &db, ofstream &log)
{
	map<string, RuleSection>::const_iterator it;
	size_t pi;
	size_t vi;
	int rk;

	log << fixed << setprecision(3);
	log << "\n===== DEBUG: all rule keys and polygons =====\n";
	log << "top_cell=" << db.top_cell << " uu2dbu=" << db.uu2dbu << "\n";

	rk = 0;

	for (it = db.rules.begin(); it != db.rules.end(); it++) {
		log << "\n--- rule[" << rk << "] key=\"" << (*it).first << "\" ---\n";
		rk++;
		log << "num_results=" << (*it).second.num_results << " comment_lines=" << (*it).second.comment_lines.size() << " polygons=" << (*it).second.polygons.size() << "\n";

		for (pi = 0; pi < (*it).second.polygons.size(); pi++) {
			const Polygon &p = (*it).second.polygons[pi];
			log << "  polygon[" << pi << "] cell=\"" << p.cell << "\" vertices_dbu:";
			for (vi = 0; vi < p.vertices_dbu.size(); vi++) {
				log << " (" << p.vertices_dbu[vi].first << " " << p.vertices_dbu[vi].second << ")";
			}
			log << "\n";
		}
	}
	log << "\n===== end DEBUG polygons =====\n";
	log.flush();
}


////////////////////////////////////////////////
//// reportParsedRdbSummary — terminal summary + log rule list; if verbose, debug polygons
////////////////////////////////////////////////
static void
reportParsedRdbSummary(const ViaRatioRdb &db, ofstream &log, bool verbose)
{
	map<string, RuleSection>::const_iterator it;

	cout << "-I- top_cell=" << db.top_cell << " uu2dbu=" << db.uu2dbu << endl;
	cout << "-I- rule count=" << db.rules.size() << endl;

	log << "\n===== rule summary (not on terminal) =====\n";
	for (it = db.rules.begin(); it != db.rules.end(); it++) {
		log << (*it).first << "  num_results=" << (*it).second.num_results << "  polygons=" << (*it).second.polygons.size() << endl;
	}
	log.flush();
	if (verbose)
		debugPrintRulesPolygonsToLog(db, log);
}


////////////////////////////////////////////////
//// resolveCdsViaVirLpp — CDS layer# from viaVir; drawing purpose# from topTech
//// Layer: oaLayer::find(tech, viaVir), getNumber().
//// Purpose: oaPurpose::find(tech, "drawing"), getNumber().
//// Returns true if both layer and drawing purpose were resolved.
////////////////////////////////////////////////
static bool
resolveCdsViaVirLpp(oaDesign *design, const string &viaVir, oaLayerNum &layerNum, oaPurposeNum &purposeNum, ostream &log)
{
	layerNum = 0;
	purposeNum = 0;

	oaTech *topTech = design->getTech();
	if (!topTech) {
		log << "-W- resolveCdsViaVirLpp: getTech() null, cannot resolve CDS LPP for viaVir \""
		    << viaVir << "\"\n";
		return false;
	}

	oaLayer *lay = oaLayer::find(topTech, oaString(viaVir.c_str()));
	if (!lay) {
		log << "-W- resolveCdsViaVirLpp: oaLayer::find failed for viaVir \"" << viaVir << "\"\n";
		return false;
	}

	layerNum = lay->getNumber();

	oaPurpose *drawPurp = oaPurpose::find(topTech, oaString("drawing"));
	if (!drawPurp) {
		log << "-W- resolveCdsViaVirLpp: oaPurpose::find(\"drawing\") failed\n";
		return false;
	}

	purposeNum = drawPurp->getNumber();
	log << "CDS viaVir \"" << viaVir << "\" layerNum=" << layerNum << " purposeNum(drawing)=" << purposeNum
	    << "\n";
	return true;
}


////////////////////////////////////////////////
//// createViasInViaContainer — mirror of SKILL createViasInViaContainer (body empty for now)
////////////////////////////////////////////////
static int
createViasInViaContainer(oaDesign *generated_cvId, const string &cellName, const ViaRatioRdb &db, const string &net, const string &viaCal, const string &viaVir, bool verbose, ostream &log)
{
	int viaErrorsCount;
	string table_key;
	oaBlock *block1;

	(void)cellName;

	viaErrorsCount = 0;

	block1 = generated_cvId->getTopBlock();
	if (!block1) {
		try {
			block1 = oaBlock::create(generated_cvId);
		} catch (oaException &ex) {
			(void)ex;
			block1 = NULL;
		}
	}

	if (!block1)
		log << "-W- createViasInViaContainer: getTopBlock returned null\n";

	table_key = "rule_" + viaCal + "_" + net + "_inserted_final";
	log << "table_key " << table_key << "\n";

	if (verbose)
		log << "creating via layer " << viaVir << " == " << viaCal << "\n";

	map<string, RuleSection>::const_iterator rsIt = db.rules.find(table_key);
	if (rsIt == db.rules.end()) {

		log << "-W- createViasInViaContainer: no RuleSection for \"" << table_key << "\"\n";

	} else {
		oaLayerNum layerNum = 0;
		oaPurposeNum purposeNum = 0;

		(void)resolveCdsViaVirLpp(generated_cvId, viaVir, layerNum, purposeNum, log);

		const RuleSection &sec = rsIt->second;
		int rectsCreatedCount = 0;

		//log << "RuleSection num_results=" << sec.num_results
		//    << " polygons=" << sec.polygons.size() << "\n";

		for (size_t pi = 0; pi < sec.polygons.size(); pi++) {

			const Polygon &p = sec.polygons[pi];
			/* log 1st and 3rd vertex only (indices 0, 2) — e.g. rect diagonal */
			if (p.vertices_dbu.size() >= 3) {
				if (verbose) {
					log << " (" << p.vertices_dbu[0].first << " " << p.vertices_dbu[0].second << ")";
					log << " (" << p.vertices_dbu[2].first << " " << p.vertices_dbu[2].second << ")";
				}
				if (block1) {
					oaCoord x0 = (oaCoord)p.vertices_dbu[0].first;
					oaCoord y0 = (oaCoord)p.vertices_dbu[0].second;
					oaCoord x2 = (oaCoord)p.vertices_dbu[2].first;
					oaCoord y2 = (oaCoord)p.vertices_dbu[2].second;
					try {
						oaRect::create(block1, layerNum, purposeNum, oaBox(x0, y0, x2, y2));
						rectsCreatedCount++;
					} catch (oaException &ex) {
						(void)ex;
						log << "-W- createViasInViaContainer: oaRect::create failed\n";
						viaErrorsCount++;
					}
				}
			}
			if (verbose)
				log << "\n";
		}

		log << "-I- createViasInViaContainer: oaRect::create succeeded count=" << rectsCreatedCount
		    << " for " << table_key << "\n";
	}

	return viaErrorsCount;
}


////////////////////////////////////////////////
//// generateViasAndPlaceMain — mirror of SKILL generateViasAndPlaceMain
//// For each net: build container name, viaCellName; open via container with OA
//// (mimic dbOpenCellViewByType(libName viaCellName view_name "maskLayout" "a")).
////////////////////////////////////////////////
static int
generateViasAndPlaceMain(const ViaRatioRdb &db, const string &cellName, const string &libName, const vector<string> &usedNets, const vector<string> &selViasCalibre, const vector<string> &selViasCDS, bool verbose, ostream &log)
{

	vector<string>::const_iterator net_it;
	size_t vi;
	string containerPostfix;
	string viaCellName;
	oaDesign *generated_cvId;
	const string view_name("layout");
	int viaErrorsCount;
	int allViasErrorsCount;
	int ret = 0;

	oaNativeNS oaNs;

	oaScalarName libOaName(oaNs, libName.c_str());
	oaScalarName viewOaName(oaNs, view_name.c_str());

	oaViewType *maskLayoutVt = oaViewType::get(oaReservedViewType(oacMaskLayout));

	oaDesign *top_level = eugOpenDesign(libName, cellName, view_name, 'a');
	if (!top_level) {
		log << "-E- generateViasAndPlaceMain: failed to open top cell " << cellName << "\n";
		return 1;
	}

	oaBlock *top_block = top_level->getTopBlock();
	if (!top_block) {
		log << "-E- generateViasAndPlaceMain: getTopBlock() returned null for " << cellName << "\n";
		top_level->close();
		return 1;
	}

	for (net_it = usedNets.begin(); net_it != usedNets.end(); net_it++) {
		const string &net = *net_it;
		log << "\nprocessing net " << net << " ...\n";

		containerPostfix.clear();
		for (vi = 0; vi < selViasCDS.size(); vi++) {
			if (vi > 0)
				containerPostfix += "_";
			containerPostfix += selViasCDS[vi];
		}

		viaCellName = cellName + "_" + containerPostfix + "__" + net;
		log << "viaCellName => " << viaCellName << "\n";


		oaScalarName viaCellOaName(oaNs, viaCellName.c_str());

		try {
			generated_cvId = oaDesign::open(libOaName, viaCellOaName, viewOaName, maskLayoutVt, 'w');
		} catch (oaCompatibilityError &ex) {
			generated_cvId = NULL;
		} catch (oaException &excp) {
			generated_cvId = NULL;
		}
		if (generated_cvId) {
			/* Top block comes from oaDesign::open(..., maskLayout, 'w'); createViasInViaContainer uses getTopBlock(). */
			log << "opened via container " << viaCellName << "\n";

			allViasErrorsCount = 0;

			for (vi = 0; vi < selViasCalibre.size(); vi++) {

				const string &viaCal = selViasCalibre[vi];

				const string &viaVir = selViasCDS[vi];

				viaErrorsCount = createViasInViaContainer(generated_cvId, cellName, db, net, viaCal, viaVir, verbose, log);

				allViasErrorsCount += viaErrorsCount;
			}
			log << "allViasErrorsCount => " << allViasErrorsCount << " for net " << net << "\n";

			generated_cvId->save();

			generated_cvId->close();

			if (doInsertCell(top_block, libName, viaCellName, view_name, cellName, oaNs) != 0) {
				ret = 1;
				break;
			}

		} else {

			log << "-E- generateViasAndPlaceMain: failed to open/create via container " << viaCellName << "\n";
			ret = 1;

		}
	}

	top_level->save();
	top_level->close();

	return ret;
}


////////////////////////////////////////////////
//// runGenerateViasAndPlace — parse workflow lists, log them, call generateViasAndPlaceMain
////////////////////////////////////////////////
static int
runGenerateViasAndPlace(const ViaRatioRdb &db, const string &cell, const string &dst_lib, const string &via_insert_nets, const string &select_vias, const string &select_cds_vias, bool verbose, ostream &log)
{

	vector<string> usedNetsList, selViasCalibreList, selViasCDSList;
	size_t i;

	parseString(via_insert_nets, usedNetsList);
	parseString(select_vias, selViasCalibreList);
	parseString(select_cds_vias, selViasCDSList);

	log << "usedNetsList: ";
	for (i = 0; i < usedNetsList.size(); i++)
		log << (i ? " " : "") << usedNetsList[i];
	log << "\n";

	log << "selViasCalibreList: ";
	for (i = 0; i < selViasCalibreList.size(); i++)
		log << (i ? " " : "") << selViasCalibreList[i];
	log << "\n";

	log << "selViasCDSList: ";
	for (i = 0; i < selViasCDSList.size(); i++)
		log << (i ? " " : "") << selViasCDSList[i];
	log << "\n";

	return generateViasAndPlaceMain(db, cell, dst_lib, usedNetsList, selViasCalibreList, selViasCDSList, verbose, log);
}


////////////////////////////////////////////////
//// Usage
////////////////////////////////////////////////
static void
Usage(const char *argv0)
{
	cerr << "Parse Calibre via_ratio.rdb (rule_* keys)." << endl;
	cerr << "usage: " << argv0 << " -r/--rdb <path> [options]" << endl;
	cerr << "  -r, --rdb                    RDB file (required)" << endl;
	cerr << "  -C, --cell                   cell" << endl;
	cerr << "  -L, --dst_lib                dst_lib" << endl;
	cerr << "  -A, --run_area               run_area" << endl;
	cerr << "  -N, --via_insert_nets        via_insert_nets" << endl;
	cerr << "  -V, --select_vias            select_vias" << endl;
	cerr << "  -S, --select_cds_vias        select_cds_vias" << endl;
	cerr << "  -v, --verbose                verbose RDB report (log polygon debug)" << endl;
	cerr << "  -h, --help" << endl;
	cerr << "  log: WSAREA/<progname>.log (WSAREA required)" << endl;
}


////////////////////////////////////////////////
//// main
////////////////////////////////////////////////
int
main(int argc, char *argv[])
{
	string rdbPath;
	string cell;
	string dst_lib;
	string run_area;
	string via_insert_nets;
	string select_vias;
	string select_cds_vias;
	string wsArea;
	string logFile;
	const char *ws;
	bool verbose;
	int c;
	int ret = 0;
	int option_index;

	if (argc <= 1) {
		Usage(argv[0]);
		return 1;
	}

	verbose = false;

	static struct option long_options[] = {
		{"help",                  no_argument,       0, 'h'},
		{"rdb",                   required_argument, 0, 'r'},
		{"cell",                  required_argument, 0, 'C'},
		{"dst_lib",               required_argument, 0, 'L'},
		{"run_area",              required_argument, 0, 'A'},
		{"via_insert_nets",       required_argument, 0, 'N'},
		{"select_vias",           required_argument, 0, 'V'},
		{"select_cds_vias",       required_argument, 0, 'S'},
		{"verbose",               no_argument,       0, 'v'},
		{0, 0, 0, 0}
	};

	option_index = 0;

	while ((c = getopt_long(argc, argv, "r:hC:L:A:N:V:S:v", long_options, &option_index)) != -1) {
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
		case 'r':
			rdbPath = string(optarg);
			break;
		case 'C':
			cell = string(optarg);
			break;
		case 'L':
			dst_lib = string(optarg);
			break;
		case 'A':
			run_area = string(optarg);
			break;
		case 'N':
			via_insert_nets = string(optarg);
			break;
		case 'V':
			select_vias = string(optarg);
			break;
		case 'S':
			select_cds_vias = string(optarg);
			break;
		case 'v':
			verbose = true;
			break;
		case '?':
			break;
		}
	}


	if (rdbPath.empty()) {
		cerr << "-E- -r/--rdb <path> is required" << endl;
		Usage(argv[0]);
		return 1;
	}

	ws = getenv("WSAREA");
	if (ws == NULL || ws[0] == '\0') {
		cerr << "-E- environment variable WSAREA is not set" << endl;
		return 1;
	}

	wsArea = ws;
	logFile = wsArea + "/" + getProgBaseName(string(argv[0])) + ".log";

	ofstream log(logFile.c_str(), ios::trunc);
	streambuf *cout_orig = cout.rdbuf();
	streambuf *cerr_orig = cerr.rdbuf();
	TeeBuf cout_tee(cout_orig, log.rdbuf());
	TeeBuf cerr_tee(cerr_orig, log.rdbuf());
	cout.rdbuf(&cout_tee);
	cerr.rdbuf(&cerr_tee);


	log << "===== workflow string arguments =====\n";
	log << "$cell=" << cell << "\n";
	log << "$dst_lib=" << dst_lib << "\n";
	log << "$run_area=" << run_area << "\n";
	log << "$via_insert_nets=" << via_insert_nets << "\n";
	log << "$select_vias=" << select_vias << "\n";
	log << "$select_cds_vias=" << select_cds_vias << "\n";
	log << "$verbose=" << (verbose ? "1" : "0") << "\n";
	log << "===== end workflow args =====\n\n";
	log.flush();

	oaDesignInit();
	map<string, string> libPathMap;
	initOpenLibsList(wsArea + "/cds.lib", libPathMap, (char *)"");

	if (ret == 0) {
		ifstream fin(rdbPath.c_str());
		if (!fin) {
			cerr << "-E- cannot open: " << rdbPath << endl;
			ret = 1;
		} else {
			ViaRatioRdb db;

			if (!parseViaRatioRdb(fin, &db)) {
				cerr << "-E- parse failed" << endl;
				ret = 1;
			} else {
				reportParsedRdbSummary(db, log, verbose);

				ret = runGenerateViasAndPlace(db, cell, dst_lib, via_insert_nets, select_vias, select_cds_vias, verbose, log);
			}
		}
	}


	cout << "see logfile " << logFile << endl;
	cout << "Finished..." << endl;

	cout.rdbuf(cout_orig);
	cerr.rdbuf(cerr_orig);

	return ret;
}
