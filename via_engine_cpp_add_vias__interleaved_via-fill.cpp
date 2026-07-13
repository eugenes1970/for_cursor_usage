#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <getopt.h>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <sstream>
#include <streambuf>
#include <string>
#include <utility>
#include <vector>

#include "cdsLibDebug.h"
#include <oaDesignDB.h>
#include <oaView.h>

using namespace std;
using namespace oa;


////////////////////////////////////////////////
//// TeeBuf — duplicate cout/cerr to log file (same as parse_via_ratio_rdb.cpp)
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
//// LogTee — RAII: open per-run log file, tee cout/cerr into it; restore on destruction.
////////////////////////////////////////////////
struct LogTee {
	ofstream log;
	streambuf *cout_orig;
	streambuf *cerr_orig;
	TeeBuf cout_tee;
	TeeBuf cerr_tee;

	LogTee(const string &logFile)
		: log(logFile.c_str(), ios::trunc),
		  cout_orig(cout.rdbuf()),
		  cerr_orig(cerr.rdbuf()),
		  cout_tee(cout_orig, log.rdbuf()),
		  cerr_tee(cerr_orig, log.rdbuf()) {
		cout.rdbuf(&cout_tee);
		cerr.rdbuf(&cerr_tee);
	}

	~LogTee() {
		cout.rdbuf(cout_orig);
		cerr.rdbuf(cerr_orig);
	}
};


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
	log << "CDS viaVir \"" << viaVir << "\"\n";
	return true;
}


////////////////////////////////////////////////
//// resolveCdsViaVirLppOrSkip — CDS LPP: viaName (viaVir) → layerNum + drawing purposeNum for oaRect; skip if false.
//// Returns false and logs -E- when resolveCdsViaVirLpp fails.
////////////////////////////////////////////////
static bool
resolveCdsViaVirLppOrSkip(oaDesign *generated_cvId, const string &viaName, oaLayerNum &layerNum, oaPurposeNum &purposeNum, ostream &log)
{
	layerNum = 0;
	purposeNum = 0;
	if (resolveCdsViaVirLpp(generated_cvId, viaName, layerNum, purposeNum, log))
		return true;
	log << "-E- resolveCdsViaVirLppOrSkip: CDS LPP not resolved for viaVir \"" << viaName << "\", skipping line\n";
	return false;
}


////////////////////////////////////////////////
//// ViaInfoReportRow — one line from vias_enclosure_report.csv (7 columns); keyed by viaName.
//// Header: viaName lowerMetal upperMetal viaWidth viaHeight minSpace minRuleName
////////////////////////////////////////////////
struct ViaInfoReportRow {
	string via_layer;
	string lower_metal;
	string upper_metal;
	string via_width;
	string via_height;
	string min_space;
	string min_rule_name;
};

typedef map<string, vector<ViaInfoReportRow> > AllViasInfoReport;

static const vector<ViaInfoReportRow> kEmptyViaInfoReportRows;


////////////////////////////////////////////////
//// CollectViaBbox — centered via cut bbox in µm (COLLECT phase; keyed by viaName in CollectDatabase).
////////////////////////////////////////////////
struct CollectViaBbox {
	double viaX_ll;
	double viaX_ur;
	double viaY_ll;
	double viaY_ur;
};

typedef map<string, vector<CollectViaBbox> > CollectDatabase;


////////////////////////////////////////////////
//// existingVia — one pre-existing via from the new LAYOUT_ERRORS format (existing_<via> groups).
//// bbox (llx, lly, urx, ury) in µm; used as a fixed obstacle during sparse filtering.
////////////////////////////////////////////////
class existingVia {
public:
	existingVia(string via, double llx, double lly, double urx, double ury)
		: via{move(via)},
		  llx{llx}, lly{lly}, urx{urx}, ury{ury}
	{
	}

	const string& getVia() const noexcept { return via; }
	double getLLX()        const noexcept { return llx; }
	double getLLY()        const noexcept { return lly; }
	double getURX()        const noexcept { return urx; }
	double getURY()        const noexcept { return ury; }

private:
	string via;
	double llx{0.0}, lly{0.0}, urx{0.0}, ury{0.0};
};


////////////////////////////////////////////////
//// Bbox — one candidate via bbox in µm (one LAYOUT_ERRORS detail row).
//// Plain aggregate (no in-class initializers) so Bbox{llx, lly, urx, ury} stays aggregate-init under C++11.
////////////////////////////////////////////////
struct Bbox {
	double llx, lly, urx, ury;
};


////////////////////////////////////////////////
//// AvailableViaIntersectionGroup — for one net#<net>#<via>#<lower_metal>#<upper_metals>, the metal
//// intersection locations where a via is available/needed: header strings stored once, plus all
//// its candidate bboxes. Memory-lean for the (potentially huge) candidate database.
////////////////////////////////////////////////
class AvailableViaIntersectionGroup {
public:
	AvailableViaIntersectionGroup(string via, string net, string lower_metal, string upper_metals)
		: via{move(via)},
		  net{move(net)},
		  lower_metal{move(lower_metal)},
		  upper_metals{move(upper_metals)}
	{
	}

	void addBox(double llx, double lly, double urx, double ury) {
		boxes.push_back(Bbox{llx, lly, urx, ury});
	}

	const string& getVia()         const noexcept { return via; }
	const string& getNet()         const noexcept { return net; }
	const string& getLowerMetal()  const noexcept { return lower_metal; }
	const string& getUpperMetals() const noexcept { return upper_metals; }
	const vector<Bbox>& getBoxes() const noexcept { return boxes; }

private:
	string via;
	string net;
	string lower_metal;
	string upper_metals;
	vector<Bbox> boxes;
};


////////////////////////////////////////////////
//// ExistingViaGroup — one existing_<via> detail group: via name stored once, plus all pre-existing
//// via bboxes (fixed obstacles during sparse filtering). Memory-lean for large LAYOUT_ERRORS files.
////////////////////////////////////////////////
class ExistingViaGroup {
public:
	ExistingViaGroup(string via)
		: via{move(via)}
	{
	}

	void addBox(double llx, double lly, double urx, double ury) {
		boxes.push_back(Bbox{llx, lly, urx, ury});
	}

	const string& getVia()         const noexcept { return via; }
	const vector<Bbox>& getBoxes() const noexcept { return boxes; }

private:
	string via;
	vector<Bbox> boxes;
};


////////////////////////////////////////////////
//// splitReportFields — split by space, tab, or comma (like parse_via_ratio_rdb parseString).
////////////////////////////////////////////////
static void splitReportFields(const string &s, vector<string> &out)
{
	out.clear();
	string field;
	for (size_t i = 0; i <= s.size(); ++i) {
		const char ch = (i < s.size()) ? s[i] : ' ';
		if (ch == ' ' || ch == '\t' || ch == ',') {
			if (!field.empty()) {
				out.push_back(field);
				field.clear();
			}
		} else {
			field += ch;
		}
	}
}


////////////////////////////////////////////////
//// viasInfoFieldAt — column value by header name; empty string if missing.
////////////////////////////////////////////////
static string
viasInfoFieldAt(const vector<string> &fields, const map<string, size_t> &colIndex, const char *colName)
{
	map<string, size_t>::const_iterator it = colIndex.find(colName);
	if (it == colIndex.end())
		return "";
	size_t idx = it->second;
	if (idx >= fields.size())
		return "";
	return fields[idx];
}


////////////////////////////////////////////////
//// rowFromViasInfoFields — one vias_enclosure_report.csv line -> ViaInfoReportRow.
////////////////////////////////////////////////
static bool
rowFromViasInfoFields(const vector<string> &fields, const map<string, size_t> &colIndex, ViaInfoReportRow &row)
{
	row = ViaInfoReportRow();
	row.via_layer = viasInfoFieldAt(fields, colIndex, "viaName");
	row.lower_metal = viasInfoFieldAt(fields, colIndex, "lowerMetal");
	row.upper_metal = viasInfoFieldAt(fields, colIndex, "upperMetal");
	row.via_width = viasInfoFieldAt(fields, colIndex, "viaWidth");
	row.via_height = viasInfoFieldAt(fields, colIndex, "viaHeight");
	row.min_space = viasInfoFieldAt(fields, colIndex, "minSpace");
	row.min_rule_name = viasInfoFieldAt(fields, colIndex, "minRuleName");
	return !row.via_layer.empty();
}


////////////////////////////////////////////////
//// loadAllViasInfoReport — read vias_enclosure_report.csv (viaName header). Returns 1 on failure.
////////////////////////////////////////////////
static int
loadAllViasInfoReport(const string &vias_sizes_info, AllViasInfoReport &out, bool verbose, ostream &log)
{
	out.clear();

	ifstream fin(vias_sizes_info.c_str());
	if (!fin) {
		log << "-E- loadAllViasInfoReport: cannot open " << vias_sizes_info << "\n";
		return 1;
	}

	log << "-I- loadAllViasInfoReport: opened " << vias_sizes_info << "\n\n";

	string line;
	map<string, size_t> colIndex;
	size_t totalRows = 0;
	size_t skippedRows = 0;

	while (getline(fin, line)) {
		if (line.empty() || line[0] == '#')
			continue;

		vector<string> fields;
		splitReportFields(line, fields);
		if (fields.empty())
			continue;

		if (colIndex.empty()) {
			for (size_t i = 0; i < fields.size(); i++)
				colIndex[fields[i]] = i;
			if (verbose)
				log << "-I- loadAllViasInfoReport: header (" << fields.size() << " columns): " << line << "\n\n";
			continue;
		}

		ViaInfoReportRow row;
		if (!rowFromViasInfoFields(fields, colIndex, row)) {
			if (verbose)
				log << "-W- loadAllViasInfoReport: skipping row with empty viaName: " << line << "\n";
			skippedRows++;
			continue;
		}

		out[row.via_layer].push_back(row);
		totalRows++;
	}

	if (colIndex.empty()) {
		log << "-E- loadAllViasInfoReport: no header line\n";
		return 1;
	}

	if (verbose) {
		log << "-I- loadAllViasInfoReport: loaded " << totalRows << " rows across "
		    << out.size() << " via_layer keys";
		if (skippedRows > 0)
			log << " (" << skippedRows << " skipped)";
		log << "\n\n";
	}

	return 0;
}


////////////////////////////////////////////////
//// getViaContainerTopBlock — get or create top block on via-container design; set dbuPerUU. Returns 1 on failure.
////////////////////////////////////////////////
static int
getViaContainerTopBlock(oaDesign *generated_cvId, oaBlock *&viaContainer, oaUInt4 &dbuPerUU, ostream &log)
{
	viaContainer = generated_cvId->getTopBlock();
	if (!viaContainer) {
		try {
			viaContainer = oaBlock::create(generated_cvId);
		} catch (oaException &ex) {
			(void)ex;
			viaContainer = NULL;
		}
	}
	if (!viaContainer) {
		log << "-E- getViaContainerTopBlock: no top block (getTopBlock null and oaBlock::create failed)\n";
		return 1;
	}
	dbuPerUU = viaContainer->getDBUPerUU();
	if (dbuPerUU > 0)
		log << "-I- getViaContainerTopBlock: DBUPerUU=" << dbuPerUU << "\n\n";
	else
		log << "-W- getViaContainerTopBlock: DBUPerUU=0 (micron->DBU scaling unavailable)\n";
	return 0;
}


////////////////////////////////////////////////
//// initViaContainerBlock — via-container top block + DBUPerUU; returns 1 on failure.
////////////////////////////////////////////////
static int
initViaContainerBlock(oaDesign *generated_cvId, oaBlock *&viaContainer, oaUInt4 &dbuPerUU, ostream &log)
{
	viaContainer = NULL;
	dbuPerUU = 0;
	if (getViaContainerTopBlock(generated_cvId, viaContainer, dbuPerUU, log) != 0)
		return 1;
	if (dbuPerUU == 0)
		return 1;
	return 0;
}


////////////////////////////////////////////////
//// strFieldToUm — parse string field to double (um); -1 if invalid.
////////////////////////////////////////////////
static double
strFieldToUm(const string &s)
{
	char *end = NULL;
	const double v = strtod(s.c_str(), &end);
	if (end == s.c_str())
		return -1.0;
	return v;
}


////////////////////////////////////////////////
//// umNearlyEqual — compare micron values (ICV rect vs report field).
//// Replaces distance nearest-match logic with exact equality matching.
////////////////////////////////////////////////
static bool
umNearlyEqual(double a, double b)
{
	return fabs(a - b) <= 1e-6;
}


////////////////////////////////////////////////
//// logViaInfoReportRow — dump one vias_enclosure_report row to log (label e.g. "best").
////////////////////////////////////////////////
static void
logViaInfoReportRow(const char *label, const ViaInfoReportRow &row,
                    double bboxIcvIntersectionWidth, double bboxIcvIntersectionHeight, ostream &log)
{
	log << "-I- " << label << " ViaInfoReportRow: via_layer=" << row.via_layer
	    << " via_width=" << row.via_width << " bboxIcvIntersectionWidth=" << bboxIcvIntersectionWidth
	    << " via_height=" << row.via_height << " bboxIcvIntersectionHeight=" << bboxIcvIntersectionHeight
	    << "\n";
}


////////////////////////////////////////////////
//// viaCutEqualsIcvBbox — report cut matches ICV box (same or rotated); cutW/cutH aligned to icvW/icvH (X/Y).
////////////////////////////////////////////////
static bool
viaCutEqualsIcvBbox(double icvW, double icvH, double viaW, double viaH, double &cutW, double &cutH)
{
	const bool sameOrientation = umNearlyEqual(icvW, viaW) && umNearlyEqual(icvH, viaH);
	const bool rotated = umNearlyEqual(icvW, viaH) && umNearlyEqual(icvH, viaW);

	if (sameOrientation) {
		cutW = viaW;
		cutH = viaH;
		return true;
	}
	if (rotated) {
		cutW = viaH;
		cutH = viaW;
		return true;
	}
	return false;
}


////////////////////////////////////////////////
//// findViaInfoRowForBbox — report row whose viaWidth×viaHeight equals ICV intersection (um).
////////////////////////////////////////////////
static bool
findViaInfoRowForBbox(double bboxIcvIntersectionWidth, double bboxIcvIntersectionHeight,
                      const vector<ViaInfoReportRow> &viaInfoRows, double &via_width_um, double &via_height_um,
                      ostream &log)
{
	via_width_um = -1.0;
	via_height_um = -1.0;

	if (viaInfoRows.empty())
		return false;

	const ViaInfoReportRow *matched = NULL;
	double cutW = 0.0;
	double cutH = 0.0;

	for (size_t i = 0; i < viaInfoRows.size(); ++i) {
		const ViaInfoReportRow &row = viaInfoRows[i];
		const double viaW = strFieldToUm(row.via_width);
		const double viaH = strFieldToUm(row.via_height);

		// Exact match: ICV intersection width × height vs ViaInfoReportRow viaW/viaH (same or rotated orientation).
		if (!viaCutEqualsIcvBbox(bboxIcvIntersectionWidth, bboxIcvIntersectionHeight, viaW, viaH, cutW, cutH)) {
			log << "-I- findViaInfoRowForBbox: no match via_layer=" << row.via_layer
			    << " cut=" << viaW << "x" << viaH << " um vs icv "
			    << bboxIcvIntersectionWidth << "x" << bboxIcvIntersectionHeight << " um\n";
			continue;
		}

		matched = &viaInfoRows[i];
		break;
	}

	if (matched == NULL) {
		log << "-W- findViaInfoRowForBbox: no row with viaWidth/viaHeight equal to icv "
		    << bboxIcvIntersectionWidth << "x" << bboxIcvIntersectionHeight << " um)\n";
		return false;
	}

	const double reportW = strFieldToUm(matched->via_width);
	const double reportH = strFieldToUm(matched->via_height);

	logViaInfoReportRow("matched", *matched, bboxIcvIntersectionWidth, bboxIcvIntersectionHeight, log);
	if (!umNearlyEqual(cutW, reportW) || !umNearlyEqual(cutH, reportH)) {
		log << "-I- findViaInfoRowForBbox: oriented cut for icv X/Y="
		    << cutW << "x" << cutH << " um (report "
		    << reportW << "x" << reportH << " um, rotated)\n";
	}
	via_width_um = cutW;
	via_height_um = cutH;
	return true;
}


////////////////////////////////////////////////
//// parseIcvLayoutErrorRectLine — ICV rect line: <cell> (x1,y1) (x2,y2) in um.
//// False if sscanf does not match.
////////////////////////////////////////////////
static bool
parseIcvLayoutErrorRectLine(const string &icvErrLine, string &parsedCellName,
                            double &x1, double &y1, double &x2, double &y2)
{
	char cellBuf[1024];
	cellBuf[0] = '\0';
	x1 = 0.0;
	y1 = 0.0;
	x2 = 0.0;
	y2 = 0.0;

	int n = sscanf(icvErrLine.c_str(), "%1023s (%lf, %lf) (%lf, %lf)",
	               cellBuf, &x1, &y1, &x2, &y2);
	if (n != 5 || cellBuf[0] == '\0')
		return false;

	parsedCellName = cellBuf;
	return true;
}


////////////////////////////////////////////////
//// centerViaCutInIcvBox — center report cut in ICV um bbox; fill µm corners and DBU coords.
////////////////////////////////////////////////
static void
centerViaCutInIcvBox(double x1, double y1, double x2, double y2,
                     double viaWidthUm, double viaHeightUm, oaUInt4 dbuPerUU,
                     double &viaX_ll, double &viaX_ur, double &viaY_ll, double &viaY_ur,
                     oaCoord &viaX_ll_dbu, oaCoord &viaX_ur_dbu,
                     oaCoord &viaY_ll_dbu, oaCoord &viaY_ur_dbu)
{
	const double viaCenterX = (x1 + x2) * 0.5;
	viaX_ll = viaCenterX - viaWidthUm * 0.5;
	viaX_ur = viaCenterX + viaWidthUm * 0.5;

	const double viaCenterY = (y1 + y2) * 0.5;
	viaY_ll = viaCenterY - viaHeightUm * 0.5;
	viaY_ur = viaCenterY + viaHeightUm * 0.5;

	viaX_ll_dbu = static_cast<oaCoord>(llround(viaX_ll * static_cast<double>(dbuPerUU)));
	viaX_ur_dbu = static_cast<oaCoord>(llround(viaX_ur * static_cast<double>(dbuPerUU)));
	viaY_ll_dbu = static_cast<oaCoord>(llround(viaY_ll * static_cast<double>(dbuPerUU)));
	viaY_ur_dbu = static_cast<oaCoord>(llround(viaY_ur * static_cast<double>(dbuPerUU)));
}


////////////////////////////////////////////////
//// appendCollectViaBbox — COLLECT: store centered cut bbox under viaName in CollectDatabase.
////////////////////////////////////////////////
static void
appendCollectViaBbox(const string &viaName, double viaX_ll, double viaX_ur, double viaY_ll, double viaY_ur,
                     CollectDatabase &collectDatabase, size_t &viasCollectedCount)
{
	CollectViaBbox bbox;
	bbox.viaX_ll = viaX_ll;
	bbox.viaX_ur = viaX_ur;
	bbox.viaY_ll = viaY_ll;
	bbox.viaY_ur = viaY_ur;
	collectDatabase[viaName].push_back(bbox);
	viasCollectedCount++;
}


////////////////////////////////////////////////
//// collectViaCutMain — COLLECT: match report cut to ICV um box; center via; append bbox to CollectDatabase.
////////////////////////////////////////////////
static bool
collectViaCutMain(const string &icvErrLine, oaBlock *viaContainer, oaLayerNum layerNum, oaPurposeNum purposeNum, oaUInt4 dbuPerUU, const string &viaName, const vector<ViaInfoReportRow> &viaInfoRows, CollectDatabase &collectDatabase, size_t &viasCollectedCount, ostream &log)
{
	string parsedCellName;
	double x1 = 0.0, y1 = 0.0, x2 = 0.0, y2 = 0.0;

	if (!parseIcvLayoutErrorRectLine(icvErrLine, parsedCellName, x1, y1, x2, y2))
		return false;

	const double bboxIcvIntersectionWidth = fabs(x2 - x1);
	const double bboxIcvIntersectionHeight = fabs(y2 - y1);

	double viaWidthUm = -1.0, viaHeightUm = -1.0;

	// Report match: cut size um aligned to icv X/Y → viaWidthUm (X span), viaHeightUm (Y span).
	const bool viaMatched = findViaInfoRowForBbox(bboxIcvIntersectionWidth, bboxIcvIntersectionHeight,
	                                              viaInfoRows, viaWidthUm, viaHeightUm, log);

	double viaX_ll = 0.0, viaX_ur = 0.0, viaY_ll = 0.0, viaY_ur = 0.0;

	oaCoord viaX_ll_dbu = 0, viaX_ur_dbu = 0, viaY_ll_dbu = 0, viaY_ur_dbu = 0;

	if (viaMatched) {
		centerViaCutInIcvBox(x1, y1, x2, y2, viaWidthUm, viaHeightUm, dbuPerUU,
		                     viaX_ll, viaX_ur, viaY_ll, viaY_ur,
		                     viaX_ll_dbu, viaX_ur_dbu, viaY_ll_dbu, viaY_ur_dbu);

		appendCollectViaBbox(viaName, viaX_ll, viaX_ur, viaY_ll, viaY_ur, collectDatabase, viasCollectedCount);

#if 0 // oaRect::create + per-cut verbose log disabled
		try {
			oaRect::create(viaContainer, layerNum, purposeNum,
			               oaBox(viaX_ll_dbu, viaY_ll_dbu, viaX_ur_dbu, viaY_ur_dbu));
			log << "-I- collectViaCutMain: oaRect::create ok\n";
		} catch (oaException &ex) {
			(void)ex;
			log << "-W- collectViaCutMain: oaRect::create failed\n";
		}

		log << "-I- via centered um: (" << fixed << setprecision(4)
		    << viaX_ll << ", " << viaY_ll << ") (" << viaX_ur << ", " << viaY_ur << ")"
		    << " cut=" << viaWidthUm << "x" << viaHeightUm << "\n";
#endif
	}

#if 0 // per-ICV-line cell/bbox verbose log disabled
	log << "-I- cell=" << parsedCellName
	    << " (" << fixed << setprecision(4) << x1 << ", " << y1 << ") (" << x2 << ", " << y2 << ") um"
	    << " bbox=" << bboxIcvIntersectionWidth << "x" << bboxIcvIntersectionHeight << " um";
	if (viaMatched) {
		log << " via_x=" << viaX_ll << "-" << viaX_ur << " um (centered, w=" << viaWidthUm << ")"
		    << " via_y=" << viaY_ll << "-" << viaY_ur << " um (centered, h=" << viaHeightUm << ")";
	}
	log << " via=" << viaName << "\n";
#endif
	return true;
}


////////////////////////////////////////////////
//// parseIcvLayoutNetSectionHeader — net#<label>#<viaName>#<lowerM>#<upperM>. True if line is a net# header.
////////////////////////////////////////////////
static bool
parseIcvLayoutNetSectionHeader(const string &line, bool &inTargetSection, string &viaName, ostream &log)
{
	if (line.compare(0, 4, "net#") != 0)
		return false;

	// net#<label>#<viaName>#<lowerM>#<upperM>  e.g. net#avss#v4#M4#M5
	// (net label must not contain '#'.)
	// Only compare(0,4,"net#") decides line start; sscanf parses the tail after "net#".
	char label[256];
	char v[64];
	char lo[64];
	char up[64];

	inTargetSection = false;
	viaName.clear();

	if (sscanf(line.c_str() + 4, "%255[^#]#%63[^#]#%63[^#]#%63s", label, v, lo, up) == 4) {
		(void)label;
		viaName = v;
		inTargetSection = true;
		log << "-I- viaName=" << viaName << " lowerM=" << lo << " upperM=" << up << "\n";
	}
	return true;
}


////////////////////////////////////////////////
//// lookupViasDataInfo — rows for ICV viaName (via_layer key in viasDataInfo). Empty if missing.
////////////////////////////////////////////////
static const vector<ViaInfoReportRow> &
lookupViasDataInfo(const string &viaName, const AllViasInfoReport &viasDataInfo, ostream &log)
{
	AllViasInfoReport::const_iterator it = viasDataInfo.find(viaName);
	if (it == viasDataInfo.end()) {
		log << "-W- lookupViasDataInfo: no vias info for via_layer \"" << viaName << "\"\n";
		return kEmptyViaInfoReportRows;
	}
	return it->second;
}


////////////////////////////////////////////////
//// collectViasMain — COLLECT: read LAYOUT_ERRORS; center cuts; fill CollectDatabase (out arg).
//// Section headers: net#<netLabel>#<viaName>#<lowerM>#<upperM>  e.g. net#avdd12#v0#M0#M1
////////////////////////////////////////////////
static int
collectViasMain(oaDesign *generated_cvId, const string &icv_layout_errors, const AllViasInfoReport &viasDataInfo, CollectDatabase &collectDatabase, ostream &log)
{
	collectDatabase.clear();

	oaBlock *viaContainer = NULL;
	oaUInt4 dbuPerUU = 0;
	if (initViaContainerBlock(generated_cvId, viaContainer, dbuPerUU, log) != 0)
		return 1;

	string icvErrLine;
	size_t lineCount = 0;
	size_t viasCollectedCount = 0;
	bool inTargetSection = false;
	string viaName;

	ifstream fin(icv_layout_errors.c_str());
	if (!fin) {
		log << "-E- cannot open " << icv_layout_errors << "\n";
		return 1;
	}

	while (getline(fin, icvErrLine)) {
		if (icvErrLine.empty())
			continue;

		// ICV parse: returns true for net# header (skip line, set via/metals); false for rect lines.
		if (parseIcvLayoutNetSectionHeader(icvErrLine, inTargetSection, viaName, log))
			continue;

		if (!inTargetSection)
			continue;

		// CDS LPP: viaName (viaVir) → layerNum + drawing purposeNum for oaRect; skip if false.
		oaLayerNum layerNum = 0;
		oaPurposeNum purposeNum = 0;
		bool lppOk = resolveCdsViaVirLpp(generated_cvId, viaName, layerNum, purposeNum, log);
		if (!lppOk) {
			log << "-E- collectViasMain: CDS LPP not resolved for viaVir \"" << viaName << "\", skipping line\n";
			continue;
		}

		// Enclosure report: viaName → CSV rows (bbox/via size); empty ref if key missing — skip rect.
		const vector<ViaInfoReportRow> &viaInfoRows = lookupViasDataInfo(viaName, viasDataInfo, log);
		if (viaInfoRows.empty())
			continue;

		// ICV rect: parse um box, match report bbox → centered cut in CollectDatabase.
		(void)collectViaCutMain(icvErrLine, viaContainer, layerNum, purposeNum, dbuPerUU, viaName, viaInfoRows, collectDatabase, viasCollectedCount, log);

		lineCount++;
	}

	log << "-I- parsed " << lineCount << " non-empty lines\n";
	return 0;
}


////////////////////////////////////////////////
//// openOaDesignWrite — oaDesign::open in write mode; NULL on compatibility/OA exception.
////////////////////////////////////////////////
static oaDesign *
openOaDesignWrite(const oaScalarName &libOaName, const oaScalarName &cellOaName, const oaScalarName &viewOaName, oaViewType *maskLayoutVt)
{
	oaDesign *d = NULL;
	try {
		d = oaDesign::open(libOaName, cellOaName, viewOaName, maskLayoutVt, 'w');
	} catch (oaCompatibilityError &ex) {
		(void)ex;
		d = NULL;
	} catch (oaException &excp) {
		(void)excp;
		d = NULL;
	}
	return d;
}


////////////////////////////////////////////////
//// logCollectViaName — per-viaName count; bbox list when verbose.
////////////////////////////////////////////////
static void
logCollectViaName(const string &viaName, const vector<CollectViaBbox> &bboxes, bool verbose, ostream &log)
{
	log << "-I-   CollectDatabase viaName=" << viaName << " count=" << bboxes.size() << "\n";
	if (!verbose)
		return;
	for (size_t i = 0; i < bboxes.size(); ++i) {
		const CollectViaBbox &bbox = bboxes[i];
		log << "-I-     [" << i << "] viaX_ll=" << fixed << setprecision(4) << bbox.viaX_ll
		    << " viaX_ur=" << bbox.viaX_ur
		    << " viaY_ll=" << bbox.viaY_ll
		    << " viaY_ur=" << bbox.viaY_ur << "\n";
	}
}


////////////////////////////////////////////////
//// logCollectDatabase — COLLECT summary: total cuts + per-viaName counts (bbox dump when verbose).
////////////////////////////////////////////////
static void
logCollectDatabase(const CollectDatabase &collectDatabase, bool verbose, ostream &log)
{
	size_t viasCollectedCount = 0;
	for (CollectDatabase::const_iterator it = collectDatabase.begin(); it != collectDatabase.end(); ++it) {
		viasCollectedCount += it->second.size();
		logCollectViaName(it->first, it->second, verbose, log);
	}

	log << "-I- collectViasMain: COLLECT " << viasCollectedCount << " via cut(s) in CollectDatabase ("
	    << collectDatabase.size() << " viaName keys)\n";
}


////////////////////////////////////////////////
//// lookupViaMinSpacing — vias_enclosure_report minSpace/minRuleName for viaName; out minSpacingUm. 1 on missing.
////////////////////////////////////////////////
static int
lookupViaMinSpacing(const string &viaName, const AllViasInfoReport &viasDataInfo, double &minSpacingUm, ostream &log)
{
	minSpacingUm = -1.0;

	AllViasInfoReport::const_iterator it = viasDataInfo.find(viaName);
	if (it == viasDataInfo.end() || it->second.empty()) {
		log << "-E- lookupViaMinSpacing: via=" << viaName << " no vias_sizes_info entry\n";
		return 1;
	}

	const ViaInfoReportRow &row = it->second.front();
	minSpacingUm = strFieldToUm(row.min_space);
	log << "-I- lookupViaMinSpacing: via=" << viaName
	    << " minSpacing=" << fixed << setprecision(4) << minSpacingUm << " minRuleName=" << row.min_rule_name << "\n\n";
	return 0;
}


////////////////////////////////////////////////
//// icvBboxGapUm — nearest edge-to-edge distance (um) between two ICV um bboxes; 0 if touch/overlap.
////////////////////////////////////////////////
static double
icvBboxGapUm(const Bbox &a, const Bbox &b)
{
	const double dx = max(max(b.llx - a.urx, a.llx - b.urx), 0.0);
	const double dy = max(max(b.lly - a.ury, a.lly - b.ury), 0.0);

	return sqrt(dx * dx + dy * dy);
}


////////////////////////////////////////////////
//// viaCutSpacingOk — true if viaCut is at least minSpacingUm from every bbox in kept and fixed lists.
////////////////////////////////////////////////
static bool
viaCutSpacingOk(const Bbox &viaCut, const vector<Bbox> &kept, const vector<Bbox> &fixed, double minSpacingUm)
{
	for (size_t i = 0; i < kept.size(); ++i) {
		if (icvBboxGapUm(viaCut, kept[i]) < minSpacingUm)
			return false;
	}

	for (size_t i = 0; i < fixed.size(); ++i) {
		if (icvBboxGapUm(viaCut, fixed[i]) < minSpacingUm)
			return false;
	}

	return true;
}


////////////////////////////////////////////////
//// viaBboxGapUm — nearest edge-to-edge distance (um) between two via bboxes; 0 if they touch/overlap.
////////////////////////////////////////////////
static double
viaBboxGapUm(const CollectViaBbox &a, const CollectViaBbox &b)
{
	const double dx = max(max(b.viaX_ll - a.viaX_ur, a.viaX_ll - b.viaX_ur), 0.0);
	const double dy = max(max(b.viaY_ll - a.viaY_ur, a.viaY_ll - b.viaY_ur), 0.0);

	return sqrt(dx * dx + dy * dy);
}


////////////////////////////////////////////////
//// greedySparseFilterViaList — file-order greedy, first wins. Keeps a candidate only if it is at
//// least minSpacingUm from every already-kept via. New-vs-new only (pre-existing layout not yet
//// considered). Axis-aware OGD/PGD refinement + ICV-DRC-based filtering still TODO.
////////////////////////////////////////////////
static void
greedySparseFilterViaList(const string &viaName, vector<CollectViaBbox> &bboxes, double minSpacingUm, ostream &log)
{
	vector<CollectViaBbox> kept;
	kept.reserve(bboxes.size());

	for (size_t i = 0; i < bboxes.size(); ++i) {
		bool tooClose = false;
		for (size_t k = 0; k < kept.size(); ++k) {
			if (viaBboxGapUm(bboxes[i], kept[k]) < minSpacingUm) {
				tooClose = true;
				break;
			}
		}

		if (!tooClose)
			kept.push_back(bboxes[i]);
	}

	log << "-I- filterCollectDatabaseSparse: via=" << viaName << " kept=" << kept.size()
	    << " of " << bboxes.size() << " (minSpacing=" << fixed << setprecision(4) << minSpacingUm << ")\n";

	bboxes.swap(kept);
}


////////////////////////////////////////////////
//// filterCollectDatabaseSparse — greedy sparse per viaName using vias_enclosure_report minSpace.
//// New-vs-new spacing only for now; ICV-DRC-based filtering to follow.
////////////////////////////////////////////////
static int
filterCollectDatabaseSparse(CollectDatabase &collectDatabase, const AllViasInfoReport &viasDataInfo, ostream &log)
{
	for (CollectDatabase::iterator it = collectDatabase.begin(); it != collectDatabase.end(); ++it) {
		double minSpacingUm = -1.0;
		if (lookupViaMinSpacing(it->first, viasDataInfo, minSpacingUm, log) != 0)
			return 1;

		greedySparseFilterViaList(it->first, it->second, minSpacingUm, log);
	}

	return 0;
}


////////////////////////////////////////////////
//// openViasContainerDesign — open vias_container_cell in write mode and init top block + DBUPerUU.
//// Returns 1 on failure.
////////////////////////////////////////////////
static int
openViasContainerDesign(const string &libName, const string &vias_container_cell, oaDesign *&generated_cvId, oaBlock *&viaContainer, oaUInt4 &dbuPerUU, ostream &log)
{
	const string view_name("layout");

	oaNativeNS oaNs;
	oaScalarName libOaName(oaNs, libName.c_str());
	oaScalarName viewOaName(oaNs, view_name.c_str());
	oaScalarName viaCellOaName(oaNs, vias_container_cell.c_str());
	oaViewType *maskLayoutVt = oaViewType::get(oaReservedViewType(oacMaskLayout));

	log << "vias_container_cell => " << vias_container_cell << "\n\n";

	generated_cvId = openOaDesignWrite(libOaName, viaCellOaName, viewOaName, maskLayoutVt);
	if (!generated_cvId) {
		log << "-E- openViasContainerDesign: failed to open/create via container " << vias_container_cell << "\n";
		return 1;
	}

	viaContainer = NULL;
	dbuPerUU = 0;
	if (initViaContainerBlock(generated_cvId, viaContainer, dbuPerUU, log) != 0)
		return 1;

	return 0;
}


////////////////////////////////////////////////
//// parseCommaSeparatedNets — split --nets (comma/space/tab) into ordered net names.
////////////////////////////////////////////////
static void
parseCommaSeparatedNets(const string &nets, vector<string> &outNets)
{
	outNets.clear();

	vector<string> fields;
	splitReportFields(nets, fields);

	for (size_t i = 0; i < fields.size(); ++i) {
		if (!fields[i].empty())
			outNets.push_back(fields[i]);
	}
}


typedef map<string, vector<Bbox> > ViaNetCandidateBuckets;


////////////////////////////////////////////////
//// bucketViaIntersectionBoxesByNet — candidate bboxes for viaName keyed by net (all groups merged per net).
////////////////////////////////////////////////
static void
bucketViaIntersectionBoxesByNet(const string &viaName, const vector<AvailableViaIntersectionGroup> &viaIntersectionGroups, ViaNetCandidateBuckets &outByNet)
{
	outByNet.clear();

	for (size_t i = 0; i < viaIntersectionGroups.size(); ++i) {
		if (viaIntersectionGroups[i].getVia() != viaName)
			continue;

		const string &net = viaIntersectionGroups[i].getNet();
		const vector<Bbox> &groupBoxes = viaIntersectionGroups[i].getBoxes();

		for (size_t j = 0; j < groupBoxes.size(); ++j)
			outByNet[net].push_back(groupBoxes[j]);
	}
}


////////////////////////////////////////////////
//// collectViaNetCandidateBuckets — bucket by net, log per-net counts; false if no candidates (skip via).
////////////////////////////////////////////////
static bool
collectViaNetCandidateBuckets(const string &viaName, const vector<AvailableViaIntersectionGroup> &viaIntersectionGroups, ViaNetCandidateBuckets &candidatesByNet, size_t &candidateBoxCount, ostream &log)
{
	bucketViaIntersectionBoxesByNet(viaName, viaIntersectionGroups, candidatesByNet);

	candidateBoxCount = 0;
	for (ViaNetCandidateBuckets::const_iterator bucketIt = candidatesByNet.begin(); bucketIt != candidatesByNet.end(); ++bucketIt) {
		candidateBoxCount += bucketIt->second.size();
		log << "-I- ViaNetCandidateBuckets viaName=" << viaName << " net=" << bucketIt->first
		    << " candidateBoxCount=" << bucketIt->second.size() << "\n\n";
	}

	if (candidateBoxCount == 0)
		return false;

	return true;
}


////////////////////////////////////////////////
//// collectExistingBoxesForVia — ExistingViaGroup bboxes for viaName (existing_<via>); fixed obstacles in FILTER.
////////////////////////////////////////////////
static void
collectExistingBoxesForVia(const string &viaName, const vector<ExistingViaGroup> &existingViaGroups, vector<Bbox> &outBoxes)
{
	outBoxes.clear();

	for (size_t i = 0; i < existingViaGroups.size(); ++i) {
		if (existingViaGroups[i].getVia() != viaName)
			continue;

		const vector<Bbox> &groupBoxes = existingViaGroups[i].getBoxes();
		for (size_t j = 0; j < groupBoxes.size(); ++j)
			outBoxes.push_back(groupBoxes[j]);
	}
}


////////////////////////////////////////////////
//// filterViaNetCandidatesByReport — match ICV intersection to viasDataInfo cut size; keep centered cut bboxes only.
//// Replaces raw intersection Bbox in each ViaNetCandidateBuckets entry; updates candidateBoxCount. false if none kept.
////////////////////////////////////////////////
static bool
filterViaNetCandidatesByReport(const vector<ViaInfoReportRow> &viaInfoRows, oaUInt4 dbuPerUU, ViaNetCandidateBuckets &candidatesByNet, size_t &candidateBoxCount, ostream &log)
{
	const size_t inputCount = candidateBoxCount;
	size_t keptCount = 0;
	size_t skippedCount = 0;

	ViaNetCandidateBuckets filtered;

	for (ViaNetCandidateBuckets::const_iterator netIt = candidatesByNet.begin(); netIt != candidatesByNet.end(); ++netIt) {
		vector<Bbox> cuts;
		cuts.reserve(netIt->second.size());

		for (size_t j = 0; j < netIt->second.size(); ++j) {
			const Bbox &icv = netIt->second[j];

			const double bboxIcvIntersectionWidth = fabs(icv.urx - icv.llx);
			const double bboxIcvIntersectionHeight = fabs(icv.ury - icv.lly);

			double viaWidthUm = -1.0, viaHeightUm = -1.0;

			if (!findViaInfoRowForBbox(bboxIcvIntersectionWidth, bboxIcvIntersectionHeight,
			                           viaInfoRows, viaWidthUm, viaHeightUm, log)) {
				skippedCount++;
				continue;
			}

			double viaX_ll = 0.0, viaX_ur = 0.0, viaY_ll = 0.0, viaY_ur = 0.0;
			oaCoord viaX_ll_dbu = 0, viaX_ur_dbu = 0, viaY_ll_dbu = 0, viaY_ur_dbu = 0;

			centerViaCutInIcvBox(icv.llx, icv.lly, icv.urx, icv.ury, viaWidthUm, viaHeightUm, dbuPerUU,
			                     viaX_ll, viaX_ur, viaY_ll, viaY_ur,
			                     viaX_ll_dbu, viaX_ur_dbu, viaY_ll_dbu, viaY_ur_dbu);

			cuts.push_back(Bbox{viaX_ll, viaY_ll, viaX_ur, viaY_ur});
			keptCount++;
		}

		if (!cuts.empty())
			filtered[netIt->first] = cuts;
	}

	candidatesByNet.swap(filtered);
	candidateBoxCount = keptCount;

	log << "-I- filterViaNetCandidatesByReport: kept=" << keptCount << " of " << inputCount
	    << " icv intersections (skipped=" << skippedCount << ")\n\n";

	return keptCount > 0;
}


////////////////////////////////////////////////
//// buildNetOrderForWaterFill — --nets order for nets that have candidates (ICV nets match configuredNets).
////////////////////////////////////////////////
static void
buildNetOrderForWaterFill(const vector<string> &configuredNets, const ViaNetCandidateBuckets &candidatesByNet, vector<string> &netOrder)
{
	netOrder.clear();

	for (size_t i = 0; i < configuredNets.size(); ++i) {
		if (candidatesByNet.find(configuredNets[i]) == candidatesByNet.end())
			continue;
		netOrder.push_back(configuredNets[i]);
	}
}


////////////////////////////////////////////////
//// ViaColumn — one net's vertical strap of candidate cuts at a common center-x (boxes share x).
////////////////////////////////////////////////
struct ViaColumn {
	double x;
	string net;
	vector<Bbox> boxes;
};


////////////////////////////////////////////////
//// buildViaColumns — group each net's candidate cuts by center-x into columns, sorted left-to-right.
////////////////////////////////////////////////
static void
buildViaColumns(const vector<string> &netOrder, const ViaNetCandidateBuckets &candidatesByNet, vector<ViaColumn> &columns)
{
	columns.clear();

	for (size_t n = 0; n < netOrder.size(); ++n) {
		const string &net = netOrder[n];
		const vector<Bbox> &cands = candidatesByNet.at(net);

		map<long, vector<Bbox> > byX;
		for (size_t i = 0; i < cands.size(); ++i) {
			const double cx = (cands[i].llx + cands[i].urx) * 0.5;
			const long key = static_cast<long>(llround(cx / 0.005));
			byX[key].push_back(cands[i]);
		}

		for (map<long, vector<Bbox> >::const_iterator it = byX.begin(); it != byX.end(); ++it) {
			ViaColumn col;
			col.x = static_cast<double>(it->first) * 0.005;
			col.net = net;
			col.boxes = it->second;
			columns.push_back(col);
		}
	}

	// Stable insertion sort by center-x (tie keeps insertion order).
	for (size_t i = 1; i < columns.size(); ++i) {
		ViaColumn cur = columns[i];
		size_t j = i;
		while (j > 0 && columns[j - 1].x > cur.x) {
			columns[j] = columns[j - 1];
			--j;
		}
		columns[j] = cur;
	}
}


////////////////////////////////////////////////
//// viaColumnConflictSpan — x-span treated as a column conflict: 1.5x the smallest column pitch
//// (blocks the immediate neighbor at 1x pitch, allows the next column at 2x pitch). minSpace fallback.
////////////////////////////////////////////////
static double
viaColumnConflictSpan(const vector<ViaColumn> &columns, double minSpacingUm)
{
	double pitch = 0.0;
	for (size_t i = 1; i < columns.size(); ++i) {
		const double d = columns[i].x - columns[i - 1].x;
		if (d > 1e-6 && (pitch == 0.0 || d < pitch))
			pitch = d;
	}

	return (pitch > 0.0) ? pitch * 1.5 : minSpacingUm;
}


////////////////////////////////////////////////
//// viaFillSwitchDeadband — placed-via imbalance allowed before switching nets, as VIA_FILL_BAND_COLUMNS
//// same-net columns worth of vias. Larger band = fewer net switches = higher total fill (each switch
//// costs one column on the column path), at the cost of coarser GND/VDD interleaving.
////////////////////////////////////////////////
static size_t
viaFillSwitchDeadband(size_t totalCandidates, size_t numColumns)
{
	const size_t VIA_FILL_BAND_COLUMNS = 20;

	if (numColumns == 0)
		return 1;

	const size_t avgColVias = (totalCandidates + numColumns / 2) / numColumns;
	const size_t deadband = avgColVias * VIA_FILL_BAND_COLUMNS;

	return (deadband < 1) ? 1 : deadband;
}


////////////////////////////////////////////////
//// waterFillSparseFilterByNet — one candidate try per net per round; global min-spacing vs kept + fixed.
//// Out keptOut is flat (placement order); placedByNet logs per-net accepted counts.
////////////////////////////////////////////////
static void
waterFillSparseFilterByNet(const vector<string> &netOrder, const ViaNetCandidateBuckets &candidatesByNet, const vector<Bbox> &fixedViaObstacles, double minSpacingUm, vector<Bbox> &keptOut, map<string, size_t> &placedByNet, ostream &log)
{
	keptOut.clear();
	placedByNet.clear();

	for (size_t i = 0; i < netOrder.size(); ++i)
		placedByNet[netOrder[i]] = 0;

	size_t totalCandidates = 0;
	for (size_t i = 0; i < netOrder.size(); ++i)
		totalCandidates += candidatesByNet.at(netOrder[i]).size();

	// Candidate cuts form per-net vertical straps (columns). Adjacent different-net columns sit
	// closer than minSpace and conflict, so only non-adjacent columns can be filled. Selecting all
	// of one net's columns (every other column) starves the other net (e.g. GND 5291 / VDD 12).
	// Instead: group cuts into columns, walk left-to-right, and when two adjacent columns of
	// different nets conflict, fill the lagging net's column — so both nets share the bank.
	vector<ViaColumn> columns;
	buildViaColumns(netOrder, candidatesByNet, columns);

	const double colMinGap = viaColumnConflictSpan(columns, minSpacingUm);

	// Net-switch deadband: columns form a path (only adjacent columns conflict), so the maximum fill
	// is ~every-other column and every net switch costs one column (a phase shift). Keep packing the
	// same net and only switch to the lagging net once it falls behind by more than this many placed
	// vias — few switches keeps total high while bounding the final GND/VDD imbalance to ~deadband.
	const size_t switchDeadbandVias = viaFillSwitchDeadband(totalCandidates, columns.size());

	double lastFilledX = -1e30;
	size_t columnsFilled = 0;

	for (size_t i = 0; i < columns.size(); ) {
		if (columns[i].x - lastFilledX < colMinGap) {
			++i;
			continue;
		}

		size_t pick = i;
		if (i + 1 < columns.size()
		    && (columns[i + 1].x - columns[i].x) < colMinGap
		    && columns[i + 1].net != columns[i].net
		    && (columns[i + 1].x - lastFilledX) >= colMinGap
		    && placedByNet[columns[i].net] >= placedByNet[columns[i + 1].net] + switchDeadbandVias) {
			pick = i + 1;
		}

		const ViaColumn &col = columns[pick];
		for (size_t b = 0; b < col.boxes.size(); ++b) {
			if (viaCutSpacingOk(col.boxes[b], keptOut, fixedViaObstacles, minSpacingUm)) {
				keptOut.push_back(col.boxes[b]);
				placedByNet[col.net]++;
			}
		}

		lastFilledX = col.x;
		columnsFilled++;
		i = pick + 1;
	}

	log << "-I- waterFillSparseFilterByNet: columns=" << columnsFilled << " kept=" << keptOut.size()
	    << " of " << totalCandidates << " (minSpacing=" << fixed << setprecision(4) << minSpacingUm << ")\n";

	for (size_t i = 0; i < netOrder.size(); ++i)
		log << "-I-   placed net=" << netOrder[i] << " count=" << placedByNet[netOrder[i]] << "\n";

	log << "\n";
}


////////////////////////////////////////////////
//// placeKeptViaCuts — PLACE: oaRect::create for each kept cut bbox (um → DBU).
////////////////////////////////////////////////
static size_t
placeKeptViaCuts(oaBlock *viaContainer, oaLayerNum layerNum, oaPurposeNum purposeNum, oaUInt4 dbuPerUU, const string &viaName, const vector<Bbox> &keptCandidates, ostream &log)
{
	size_t placedCount = 0;

	for (size_t i = 0; i < keptCandidates.size(); ++i) {
		const Bbox &viaCut = keptCandidates[i];

		oaCoord llx_dbu = static_cast<oaCoord>(llround(viaCut.llx * static_cast<double>(dbuPerUU)));
		oaCoord lly_dbu = static_cast<oaCoord>(llround(viaCut.lly * static_cast<double>(dbuPerUU)));
		oaCoord urx_dbu = static_cast<oaCoord>(llround(viaCut.urx * static_cast<double>(dbuPerUU)));
		oaCoord ury_dbu = static_cast<oaCoord>(llround(viaCut.ury * static_cast<double>(dbuPerUU)));

		try {
			oaRect::create(viaContainer, layerNum, purposeNum, oaBox(llx_dbu, lly_dbu, urx_dbu, ury_dbu));
			placedCount++;
		} catch (oaException &ex) {
			(void)ex;
			log << "-W- placeKeptViaCuts: via=" << viaName << " [" << i << "] oaRect::create failed\n";
		}
	}

	log << "-I- placeKeptViaCuts: via=" << viaName << " placed=" << placedCount
	    << " of " << keptCandidates.size() << "\n\n";

	return placedCount;
}


////////////////////////////////////////////////
//// fillViasNetsContainerMain — generateViasAndPlaceMain-style OA open/close
//// Only opens vias_container_cell in write mode, saves, and closes.
//// No top-level cell open/insert here.
////////////////////////////////////////////////
static int
fillViasNetsContainerMain(const string &cellName, const string &libName, const string &nets, const string &vias_container_cell, const AllViasInfoReport &viasDataInfo, const vector<AvailableViaIntersectionGroup> &viaIntersectionGroups, const vector<ExistingViaGroup> &existingViaGroups, bool verbose, ostream &log)
{
	(void)cellName;
	(void)verbose;

	vector<string> configuredNets;
	parseCommaSeparatedNets(nets, configuredNets);

	oaDesign *generated_cvId = NULL;
	oaBlock *viaContainer = NULL;
	oaUInt4 dbuPerUU = 0;
	if (openViasContainerDesign(libName, vias_container_cell, generated_cvId, viaContainer, dbuPerUU, log) != 0)
		return 1;

	for (AllViasInfoReport::const_iterator viaIt = viasDataInfo.begin(); viaIt != viasDataInfo.end(); ++viaIt) {
		const string &viaName = viaIt->first;
		const vector<ViaInfoReportRow> &viaInfoRows = viaIt->second;

		oaLayerNum layerNum = 0;
		oaPurposeNum purposeNum = 0;
		if (!resolveCdsViaVirLppOrSkip(generated_cvId, viaName, layerNum, purposeNum, log))
			continue;

		ViaNetCandidateBuckets candidatesByNet;
		size_t candidateBoxCount = 0;
		if (!collectViaNetCandidateBuckets(viaName, viaIntersectionGroups, candidatesByNet, candidateBoxCount, log))
			continue;

		if (!filterViaNetCandidatesByReport(viaInfoRows, dbuPerUU, candidatesByNet, candidateBoxCount, log))
			continue;

		vector<string> netOrder;
		buildNetOrderForWaterFill(configuredNets, candidatesByNet, netOrder);

		vector<Bbox> fixedViaObstacles;
		collectExistingBoxesForVia(viaName, existingViaGroups, fixedViaObstacles);

		double minSpacingUm = -1.0;
		if (lookupViaMinSpacing(viaName, viasDataInfo, minSpacingUm, log) != 0)
			continue;

		vector<Bbox> keptCandidates;
		map<string, size_t> placedByNet;
		waterFillSparseFilterByNet(netOrder, candidatesByNet, fixedViaObstacles, minSpacingUm, keptCandidates, placedByNet, log);

		placeKeptViaCuts(viaContainer, layerNum, purposeNum, dbuPerUU, viaName, keptCandidates, log);
	}

	log << "opened via container " << libName << "/" << vias_container_cell << "\n\n";
	generated_cvId->save();
	generated_cvId->close();
	log << "closed via container " << vias_container_cell << "\n\n";

	return 0;
}


////////////////////////////////////////////////
//// Usage
////////////////////////////////////////////////
static void
Usage(const char *argv0)
{
	cerr << "Via-engine C++ helper: OA init + cds.lib mapping (stub after initOpenLibsList)." << endl;
	cerr << "usage: " << argv0 << " [options]" << endl;
	cerr << "  -A, --run_area               job run area directory" << endl;
	cerr << "  -C, --cell                   top cell name" << endl;
	cerr << "  -L, --dst_lib                destination OA library" << endl;
	cerr << "  -N, --net                    net name" << endl;
	cerr << "  -R, --select_runset_vias     runset via names (comma or space separated)" << endl;
	cerr << "  -S, --select_cds_vias        CDS via names (comma or space separated)" << endl;
	cerr << "  -B, --vias_container_cell    vias container cell name" << endl;
	cerr << "  -E, --icv_layout_errors      path to <cell>.LAYOUT_ERRORS for the net" << endl;
	cerr << "  -G, --vias_sizes_info  vias_enclosure_report.csv (viaName lowerMetal upperMetal viaWidth viaHeight minSpace minRuleName)" << endl;
	cerr << "  -v, --verbose                verbose enclosure report load (log per via_layer)" << endl;
	cerr << "  -h, --help" << endl;
	cerr << "  log: WSAREA/<progname>_<net>.log (WSAREA required)" << endl;
}


////////////////////////////////////////////////
//// parseArgs — getopt_long option parsing loop; fills argument variables.
//// Options (long / short → out variable):
////   -A --run_area            run_area
////   -C --cell                cell
////   -L --dst_lib             dst_lib
////   -N --nets                nets
////   -R --select_runset_vias  select_runset_vias
////   -S --select_cds_vias     select_cds_vias
////   -B --vias_container_cell  vias_container_cell
////   -E --icv_layout_errors   icv_layout_errors
////   -G --vias_sizes_info     vias_sizes_info
////   -v --verbose             verbose
////   -h --help                prints Usage, returns PARSE_ARGS_HELP
//// Unknown ('?') / default options are ignored. Returns PARSE_ARGS_HELP
//// when -h/--help was requested (main returns 0); else PARSE_ARGS_OK.
////////////////////////////////////////////////
enum ParseArgsStatus {
	PARSE_ARGS_OK = 0,
	PARSE_ARGS_HELP = 1
};

static int
parseArgs(int argc, char *argv[], string &run_area, string &cell, string &dst_lib, string &nets, string &select_runset_vias, string &select_cds_vias, string &vias_container_cell, string &icv_layout_errors, string &vias_sizes_info, bool &verbose)
{
	static struct option long_options[] = {
		{"help",                  no_argument,       0, 'h'},
		{"run_area",              required_argument, 0, 'A'},
		{"cell",                  required_argument, 0, 'C'},
		{"dst_lib",               required_argument, 0, 'L'},
		{"nets",                  required_argument, 0, 'N'},
		{"select_runset_vias",    required_argument, 0, 'R'},
		{"select_cds_vias",       required_argument, 0, 'S'},
		{"vias_container_cell",   required_argument, 0, 'B'},
		{"icv_layout_errors",     required_argument, 0, 'E'},
		{"vias_sizes_info", required_argument, 0, 'G'},
		{"verbose",               no_argument,       0, 'v'},
		{0, 0, 0, 0}
	};

	int c;
	int option_index = 0;

	while ((c = getopt_long(argc, argv, "hA:C:L:N:R:S:B:E:G:v", long_options, &option_index)) != -1) {
		switch (c) {
		case 0:
			break;
		case 'h':
			Usage(argv[0]);
			return PARSE_ARGS_HELP;
		case 'A':
			run_area = string(optarg);
			break;
		case 'C':
			cell = string(optarg);
			break;
		case 'L':
			dst_lib = string(optarg);
			break;
		case 'N':
			nets = string(optarg);
			break;
		case 'R':
			select_runset_vias = string(optarg);
			break;
		case 'S':
			select_cds_vias = string(optarg);
			break;
		case 'B':
			vias_container_cell = string(optarg);
			break;
		case 'E':
			icv_layout_errors = string(optarg);
			break;
		case 'G':
			vias_sizes_info = string(optarg);
			break;
		case 'v':
			verbose = true;
			break;
		case '?':
			break;
		default:
			break;
		}
	}

	return PARSE_ARGS_OK;
}


////////////////////////////////////////////////
//// logWorkflowArgs — dump the parsed workflow string arguments to log (debug/replay).
////////////////////////////////////////////////
static void
logWorkflowArgs(const string &run_area, const string &cell, const string &dst_lib, const string &nets, const string &select_runset_vias, const string &select_cds_vias, const string &vias_container_cell, const string &icv_layout_errors, const string &vias_sizes_info, ostream &log)
{
	log << "===== workflow string arguments =====\n\n";
	log << "run_area=" << run_area << "\n\n";
	log << "cell=" << cell << "\n\n";
	log << "dst_lib=" << dst_lib << "\n\n";
	log << "nets=" << nets << "\n\n";
	log << "select_runset_vias=" << select_runset_vias << "\n\n";
	log << "select_cds_vias=" << select_cds_vias << "\n\n";
	log << "vias_container_cell=" << vias_container_cell << "\n\n";
	log << "icv_layout_errors=" << icv_layout_errors << "\n\n";
	log << "vias_sizes_info=" << vias_sizes_info << "\n\n";
	log << "===== end workflow args =====\n\n";
	log.flush();
}


////////////////////////////////////////////////
//// initOaAndLibs — OA init + cds.lib path mapping (initOpenLibsList) under WSAREA.
////////////////////////////////////////////////
static void
initOaAndLibs(const string &wsArea, ostream &log)
{
	(void)log;
	oaDesignInit();
	map<string, string> libPathMap;
	initOpenLibsList(wsArea + "/cds.lib", libPathMap, (char *)"");

	cout << "-I- via_engine_cpp_add_vias: OA initialized; cds.lib paths loaded; via container open/close done." << endl << endl;
}


////////////////////////////////////////////////
//// parseViaCandidateHeader — net#<net>#<via>#<lowerMetal>#<upperMetals> detail header (column 0).
//// True (and fills out args) only when the tail after "net#" splits into 4 '#'-delimited tokens.
////////////////////////////////////////////////
static bool
parseViaCandidateHeader(const string &line, string &net, string &via, string &lowerMetal, string &upperMetals)
{
	if (line.compare(0, 4, "net#") != 0)
		return false;

	char n[256];
	char v[64];
	char lo[64];
	char up[64];

	// net#<net>#<via>#<lowerMetal>#<upperMetals>  e.g. net#GND#bv0#BM0#BM1
	if (sscanf(line.c_str() + 4, "%255[^#]#%63[^#]#%63[^#]#%63s", n, v, lo, up) != 4)
		return false;

	net          = n;
	via          = v;
	lowerMetal   = lo;
	upperMetals  = up;

	return true;
}


////////////////////////////////////////////////
//// parseLayoutErrorBboxRow — detail row <cell> (llx, lly) (urx, ury) in µm. True if it parses.
////////////////////////////////////////////////
static bool
parseLayoutErrorBboxRow(const string &line, double &llx, double &lly, double &urx, double &ury)
{
	char cell[256];

	if (sscanf(line.c_str(), "%255s (%lf, %lf) (%lf, %lf)", cell, &llx, &lly, &urx, &ury) != 5)
		return false;

	return true;
}


////////////////////////////////////////////////
//// tryBeginViaIntersectionGroup — if line is a net#<net>#<via>#<lo>#<up> detail header, append a new
//// AvailableViaIntersectionGroup and return true; otherwise return false.
////////////////////////////////////////////////
static bool
tryBeginViaIntersectionGroup(const string &line, vector<AvailableViaIntersectionGroup> &viaIntersectionGroups, ostream &log)
{
	string net, via, lowerMetal, upperMetals;
	if (!parseViaCandidateHeader(line, net, via, lowerMetal, upperMetals))
		return false;

	viaIntersectionGroups.push_back(AvailableViaIntersectionGroup(via, net, lowerMetal, upperMetals));

	log << "-I- parseIcvLayoutErrorsViaGroups: group net=" << net << " via=" << via
	    << " lowerMetal=" << lowerMetal << " upperMetals=" << upperMetals << "\n\n";

	return true;
}


////////////////////////////////////////////////
//// parseIcvLayoutErrorsViaGroups — fill AvailableViaIntersectionGroup list from net#<net>#<via>#<lo>#<up> detail groups in
//// LAYOUT_ERRORS. existing_<via> groups (and any non-net# header) end the current group. Each group
//// stores its header strings once; bbox rows are added to the most recent group.
////////////////////////////////////////////////
static int
parseIcvLayoutErrorsViaGroups(const string &icv_layout_errors, vector<AvailableViaIntersectionGroup> &viaIntersectionGroups, ostream &log)
{
	viaIntersectionGroups.clear();

	ifstream fin(icv_layout_errors.c_str());
	if (!fin) {
		log << "-E- parseIcvLayoutErrorsViaGroups: cannot open " << icv_layout_errors << "\n";
		return 1;
	}

	bool inCandidateGroup = false;

	string line;
	while (getline(fin, line)) {
		if (line.empty())
			continue;

		if (tryBeginViaIntersectionGroup(line, viaIntersectionGroups, log)) {
			inCandidateGroup = true;
			continue;
		}

		// existing_<via> detail header ends the current candidate group (handled separately later).
		if (line.compare(0, 9, "existing_") == 0) {
			inCandidateGroup = false;
			continue;
		}

		if (!inCandidateGroup)
			continue;

		double llx = 0.0, lly = 0.0, urx = 0.0, ury = 0.0;
		if (!parseLayoutErrorBboxRow(line, llx, lly, urx, ury))
			continue;

		viaIntersectionGroups.back().addBox(llx, lly, urx, ury);
	}

	size_t totalBoxes = 0;
	for (size_t i = 0; i < viaIntersectionGroups.size(); ++i)
		totalBoxes += viaIntersectionGroups[i].getBoxes().size();

	log << "-I- parseIcvLayoutErrorsViaGroups: parsed " << viaIntersectionGroups.size()
	    << " via intersection groups, " << totalBoxes << " candidate bboxes\n\n";

	return 0;
}


////////////////////////////////////////////////
//// parseExistingViaHeader — existing_<via> detail header (column 0). True and out via if matched.
////////////////////////////////////////////////
static bool
parseExistingViaHeader(const string &line, string &via)
{
	if (line.compare(0, 9, "existing_") != 0)
		return false;

	via = line.substr(9);
	if (via.empty())
		return false;

	return true;
}


////////////////////////////////////////////////
//// tryBeginExistingViaGroup — if line is an existing_<via> detail header, append a new ExistingViaGroup
//// and return true; otherwise return false.
////////////////////////////////////////////////
static bool
tryBeginExistingViaGroup(const string &line, vector<ExistingViaGroup> &existingViaGroups, ostream &log)
{
	string via;
	if (!parseExistingViaHeader(line, via))
		return false;

	existingViaGroups.push_back(ExistingViaGroup(via));

	log << "-I- parseIcvLayoutErrorsExistingVias: group via=" << via << "\n\n";

	return true;
}


////////////////////////////////////////////////
//// handleExistingViaLayoutErrorLine — one LAYOUT_ERRORS line for existing_<via> parsing: begin/end
//// group state and append bbox rows to the current ExistingViaGroup.
////////////////////////////////////////////////
static void
handleExistingViaLayoutErrorLine(const string &line, vector<ExistingViaGroup> &existingViaGroups, bool &inExistingGroup, ostream &log)
{
	if (line.empty())
		return;

	if (tryBeginExistingViaGroup(line, existingViaGroups, log)) {
		inExistingGroup = true;
		return;
	}

	// net# detail header ends the current existing group (handled by parseIcvLayoutErrorsViaGroups).
	if (line.compare(0, 4, "net#") == 0) {
		inExistingGroup = false;
		return;
	}

	if (!inExistingGroup)
		return;

	double llx = 0.0, lly = 0.0, urx = 0.0, ury = 0.0;
	if (!parseLayoutErrorBboxRow(line, llx, lly, urx, ury))
		return;

	existingViaGroups.back().addBox(llx, lly, urx, ury);
}


////////////////////////////////////////////////
//// parseIcvLayoutErrorsExistingVias — fill ExistingViaGroup list from existing_<via> detail groups in
//// LAYOUT_ERRORS. net#<net>#… headers end the current group. Each group stores via once; bbox rows
//// are added to the most recent group. (FILTER: fixed obstacles — to follow.)
////////////////////////////////////////////////
static int
parseIcvLayoutErrorsExistingVias(const string &icv_layout_errors, vector<ExistingViaGroup> &existingViaGroups, ostream &log)
{
	existingViaGroups.clear();

	ifstream fin(icv_layout_errors.c_str());
	if (!fin) {
		log << "-E- parseIcvLayoutErrorsExistingVias: cannot open " << icv_layout_errors << "\n";
		return 1;
	}

	bool inExistingGroup = false;

	string line;
	while (getline(fin, line))
		handleExistingViaLayoutErrorLine(line, existingViaGroups, inExistingGroup, log);

	size_t totalBoxes = 0;
	for (size_t i = 0; i < existingViaGroups.size(); ++i)
		totalBoxes += existingViaGroups[i].getBoxes().size();

	log << "-I- parseIcvLayoutErrorsExistingVias: parsed " << existingViaGroups.size()
	    << " existing via groups, " << totalBoxes << " pre-existing bboxes\n\n";

	return 0;
}


////////////////////////////////////////////////
//// loadInfoAndFillContainer — load vias_sizes_info, then fill via container. 1 on failure.
////////////////////////////////////////////////
static int
loadInfoAndFillContainer(const string &cell, const string &dst_lib, const string &nets, const string &vias_container_cell, const string &icv_layout_errors, const string &vias_sizes_info, bool verbose, ostream &log)
{
	AllViasInfoReport viasDataInfo;
	if (loadAllViasInfoReport(vias_sizes_info, viasDataInfo, verbose, log) != 0)
		return 1;

	vector<AvailableViaIntersectionGroup> viaIntersectionGroups;
	if (parseIcvLayoutErrorsViaGroups(icv_layout_errors, viaIntersectionGroups, log) != 0)
		return 1;

	vector<ExistingViaGroup> existingViaGroups;
	if (parseIcvLayoutErrorsExistingVias(icv_layout_errors, existingViaGroups, log) != 0)
		return 1;

	// PLACE: placeKeptViaCuts in fillViasNetsContainerMain (oaRect::create from keptCandidates).
	if (fillViasNetsContainerMain(cell, dst_lib, nets, vias_container_cell, viasDataInfo, viaIntersectionGroups, existingViaGroups, verbose, log) != 0)
		return 1;

	return 0;
}


////////////////////////////////////////////////
//// main
////////////////////////////////////////////////
int
main(int argc, char *argv[])
{
	string run_area, cell, dst_lib, nets, select_runset_vias, select_cds_vias, vias_container_cell, icv_layout_errors, vias_sizes_info, wsArea, logFile;

	bool verbose = false;

	if (argc <= 1) {
		Usage(argv[0]);
		return 1;
	}

	if (parseArgs(argc, argv, run_area, cell, dst_lib, nets, select_runset_vias, select_cds_vias, vias_container_cell, icv_layout_errors, vias_sizes_info, verbose) == PARSE_ARGS_HELP) {
		return 0;
	}

	if (run_area.empty() || cell.empty() || dst_lib.empty()
	    || nets.empty() || select_runset_vias.empty() || select_cds_vias.empty() || vias_container_cell.empty() || icv_layout_errors.empty() || vias_sizes_info.empty()) {
		cerr << "-E- all of --run_area --cell --dst_lib --nets --select_runset_vias --select_cds_vias --vias_container_cell --icv_layout_errors --vias_sizes_info are required" << endl;
		Usage(argv[0]);
		return 1;
	}

	wsArea = getenv("WSAREA") ? getenv("WSAREA") : "";

	if (wsArea.empty()) {
		cerr << "-E- environment variable WSAREA is not set" << endl;
		return 1;
	}

	logFile = wsArea + "/" + getProgBaseName(string(argv[0])) + "_" + cell + "_" + nets + ".log";

	LogTee logTee(logFile);
	ostream &log = logTee.log;

	logWorkflowArgs(run_area, cell, dst_lib, nets, select_runset_vias, select_cds_vias, vias_container_cell, icv_layout_errors, vias_sizes_info, log);

	initOaAndLibs(wsArea, log);

	if (loadInfoAndFillContainer(cell, dst_lib, nets, vias_container_cell, icv_layout_errors, vias_sizes_info, verbose, log) != 0)
		return 1;

	cout << "see logfile " << logFile << endl << endl;
	cout << "Finished..." << endl;

	return 0;
}
