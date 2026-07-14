#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <ctime>
#include <getopt.h>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <set>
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

	streamsize xsputn(const char *s, streamsize n) {
		const streamsize wa = a->sputn(s, n);
		const streamsize wb = b->sputn(s, n);
		return min(wa, wb);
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
//// ViaCutClassRow — one line from vias_cutclass_spacing.csv; keyed by viaName.
//// Header: viaName cutClassName cutWidth cutHeight fixedOri minSpaceH minSpaceHRef
////         minSpaceV minSpaceVRef minSpaceCorner minSpaceCornerRef group notes
////////////////////////////////////////////////
struct ViaCutClassRow {
	string via_name;
	string cut_class_name;
	string cut_width;
	string cut_height;
	string fixed_ori;
	string min_space_h;
	string min_space_h_ref;
	string min_space_v;
	string min_space_v_ref;
	string min_space_corner;
	string min_space_corner_ref;
	string group;
	string notes;
};

//// CutClassSpacingByVia — all cut-class spacing rows from vias_cutclass_spacing.csv, keyed by viaName.
typedef map<string, vector<ViaCutClassRow> > CutClassSpacingByVia;

static const vector<ViaCutClassRow> kEmptyViaCutClassRows;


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
//// FilteredViaCut — centered cut bbox plus directional spacing from matched cut-class row (Steps 4–5).
//// min_spacing_um = max(H,V,corner) retained for summary logging.
////////////////////////////////////////////////
struct FilteredViaCut {
	Bbox box;
	string net;
	double min_space_h_um;
	double min_space_v_um;
	double min_space_corner_um;
	double min_spacing_um;
};


typedef map<string, vector<FilteredViaCut> > ViaNetFilteredBuckets;


////////////////////////////////////////////////
//// PlacedViaRect — one successfully created via cut (viaName + net + µm bbox) for the added-vias .err dump.
////////////////////////////////////////////////
struct PlacedViaRect {
	string via_name;
	string net;
	Bbox box;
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
//// isCutClassSpacingCommentLine — skip blank lines and ';' / '#' comment lines in vias_cutclass_spacing.csv.
////////////////////////////////////////////////
static bool
isCutClassSpacingCommentLine(const string &line)
{
	size_t i = 0;
	while (i < line.size() && (line[i] == ' ' || line[i] == '\t'))
		++i;
	if (i >= line.size())
		return true;
	return line[i] == ';' || line[i] == '#';
}


////////////////////////////////////////////////
//// rowFromCutClassSpacingFields — one vias_cutclass_spacing.csv line -> ViaCutClassRow.
////////////////////////////////////////////////
static bool
rowFromCutClassSpacingFields(const vector<string> &fields, const map<string, size_t> &colIndex, ViaCutClassRow &row)
{
	row = ViaCutClassRow();
	row.via_name = viasInfoFieldAt(fields, colIndex, "viaName");
	row.cut_class_name = viasInfoFieldAt(fields, colIndex, "cutClassName");
	row.cut_width = viasInfoFieldAt(fields, colIndex, "cutWidth");
	row.cut_height = viasInfoFieldAt(fields, colIndex, "cutHeight");
	row.fixed_ori = viasInfoFieldAt(fields, colIndex, "fixedOri");
	row.min_space_h = viasInfoFieldAt(fields, colIndex, "minSpaceH");
	row.min_space_h_ref = viasInfoFieldAt(fields, colIndex, "minSpaceHRef");
	row.min_space_v = viasInfoFieldAt(fields, colIndex, "minSpaceV");
	row.min_space_v_ref = viasInfoFieldAt(fields, colIndex, "minSpaceVRef");
	row.min_space_corner = viasInfoFieldAt(fields, colIndex, "minSpaceCorner");
	row.min_space_corner_ref = viasInfoFieldAt(fields, colIndex, "minSpaceCornerRef");
	row.group = viasInfoFieldAt(fields, colIndex, "group");
	row.notes = viasInfoFieldAt(fields, colIndex, "notes");
	return !row.via_name.empty();
}


////////////////////////////////////////////////
//// logViaCutClassSpacingSummary — per-viaName cut-class row counts after load.
////////////////////////////////////////////////
static void
logViaCutClassSpacingSummary(const CutClassSpacingByVia &data, ostream &log)
{
	log << "-I- loadAllViaCutClassSpacing: viaName keys (" << data.size() << "):\n";
	for (CutClassSpacingByVia::const_iterator it = data.begin(); it != data.end(); ++it)
		log << "-I-   viaName=" << it->first << " cutClassRows=" << it->second.size() << "\n";
	log << "\n";
}


////////////////////////////////////////////////
//// loadAllViaCutClassSpacing — read vias_cutclass_spacing.csv (viaName header). Returns 1 on failure.
////////////////////////////////////////////////
static int
loadAllViaCutClassSpacing(const string &vias_sizes_info, CutClassSpacingByVia &out, bool verbose, ostream &log)
{
	out.clear();

	ifstream fin(vias_sizes_info.c_str());
	if (!fin) {
		log << "-E- loadAllViaCutClassSpacing: cannot open " << vias_sizes_info << "\n";
		return 1;
	}

	log << "-I- loadAllViaCutClassSpacing: opened " << vias_sizes_info << "\n\n";

	string line;
	map<string, size_t> colIndex;
	size_t totalRows = 0;
	size_t skippedRows = 0;

	while (getline(fin, line)) {
		if (isCutClassSpacingCommentLine(line))
			continue;

		vector<string> fields;
		splitReportFields(line, fields);
		if (fields.empty())
			continue;

		if (colIndex.empty()) {
			for (size_t i = 0; i < fields.size(); i++)
				colIndex[fields[i]] = i;
			if (colIndex.find("viaName") == colIndex.end()) {
				log << "-E- loadAllViaCutClassSpacing: header missing viaName column: " << line << "\n";
				return 1;
			}
			if (verbose)
				log << "-I- loadAllViaCutClassSpacing: header (" << fields.size() << " columns): " << line << "\n\n";
			continue;
		}

		ViaCutClassRow row;
		if (!rowFromCutClassSpacingFields(fields, colIndex, row)) {
			if (verbose)
				log << "-W- loadAllViaCutClassSpacing: skipping row with empty viaName: " << line << "\n";
			skippedRows++;
			continue;
		}

		out[row.via_name].push_back(row);
		totalRows++;
	}

	if (colIndex.empty()) {
		log << "-E- loadAllViaCutClassSpacing: no header line\n";
		return 1;
	}

	log << "-I- loadAllViaCutClassSpacing: loaded " << totalRows << " rows across "
	    << out.size() << " viaName keys";
	if (skippedRows > 0)
		log << " (" << skippedRows << " skipped)";
	log << "\n\n";

	if (verbose)
		logViaCutClassSpacingSummary(out, log);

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
			log << "-E- getViaContainerTopBlock: oaBlock::create failed: " << ex.getMsg() << "\n";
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
//// umNearlyEqual — compare micron values (ICV rect vs report / cut-class field).
////////////////////////////////////////////////
static bool
umNearlyEqual(double a, double b)
{
	return fabs(a - b) <= 1e-6;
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
//// logViaCutClassRow — dump one vias_cutclass_spacing.csv row to log (label e.g. "matched").
////////////////////////////////////////////////
static void
logViaCutClassRow(const char *label, const ViaCutClassRow &row, double icvW, double icvH,
                  double cutW, double cutH, ostream &log)
{
	log << "-I- " << label << " ViaCutClassRow: viaName=" << row.via_name
	    << " cutClassName=" << row.cut_class_name
	    << " cut=" << cutW << "x" << cutH << " um icv=" << icvW << "x" << icvH << " um"
	    << " minSpaceH=" << row.min_space_h << " minSpaceV=" << row.min_space_v
	    << " minSpaceCorner=" << row.min_space_corner
	    << " group=" << row.group << "\n";
}


////////////////////////////////////////////////
//// cutClassRowAllowsRotation — true when cut class is not fixedOrientation-only.
////////////////////////////////////////////////
static bool
cutClassRowAllowsRotation(const ViaCutClassRow &row)
{
	return row.fixed_ori != "fixed";
}


////////////////////////////////////////////////
//// viaCutFitsIcvBbox — cut class fits inside ICV intersection (same or rotated when allowed).
//// outCutW/outCutH are oriented to icv X/Y for centerViaCutInIcvBox.
////////////////////////////////////////////////
static bool
viaCutFitsIcvBbox(double icvW, double icvH, double cutW, double cutH, bool allowRotate,
                  double &outCutW, double &outCutH)
{
	const double tol = 1e-6;

	if (cutW <= icvW + tol && cutH <= icvH + tol) {
		outCutW = cutW;
		outCutH = cutH;
		return true;
	}

	if (allowRotate && cutH <= icvW + tol && cutW <= icvH + tol) {
		outCutW = cutH;
		outCutH = cutW;
		return true;
	}

	return false;
}


////////////////////////////////////////////////
//// cutClassRowSizeUm — cutWidth/cutHeight from one ViaCutClassRow (um).
////////////////////////////////////////////////
static void
cutClassRowSizeUm(const ViaCutClassRow &row, double &cutW, double &cutH)
{
	cutW = strFieldToUm(row.cut_width);
	cutH = strFieldToUm(row.cut_height);
}


////////////////////////////////////////////////
//// tryOrientedCutClassFit — true when row cut fits icvW×icvH; out dims aligned to icv X/Y.
////////////////////////////////////////////////
static bool
tryOrientedCutClassFit(double icvW, double icvH, const ViaCutClassRow &row,
                       double &orientedCutW, double &orientedCutH)
{
	double rowCutW = 0.0;
	double rowCutH = 0.0;

	cutClassRowSizeUm(row, rowCutW, rowCutH);
	return viaCutFitsIcvBbox(icvW, icvH, rowCutW, rowCutH, cutClassRowAllowsRotation(row),
	                         orientedCutW, orientedCutH);
}


////////////////////////////////////////////////
//// cutClassRowExactlyMatchesIcv — true when row cut W×H equals icvW×icvH (same or rotated).
////////////////////////////////////////////////
static bool
cutClassRowExactlyMatchesIcv(double icvW, double icvH, const ViaCutClassRow &row,
                             double &exactCutW, double &exactCutH)
{
	double rowCutW = 0.0;
	double rowCutH = 0.0;

	cutClassRowSizeUm(row, rowCutW, rowCutH);
	return viaCutEqualsIcvBbox(icvW, icvH, rowCutW, rowCutH, exactCutW, exactCutH);
}


////////////////////////////////////////////////
//// updateLargestCutClassFit — keep the largest-area oriented cut seen so far.
////////////////////////////////////////////////
static void
updateLargestCutClassFit(const ViaCutClassRow &row, double orientedCutW, double orientedCutH,
                           const ViaCutClassRow *&bestFit, double &bestCutW, double &bestCutH, double &bestArea)
{
	const double area = orientedCutW * orientedCutH;

	if (area > bestArea) {
		bestArea = area;
		bestFit = &row;
		bestCutW = orientedCutW;
		bestCutH = orientedCutH;
	}
}


////////////////////////////////////////////////
//// findViaCutClassForIcvBbox — pick cut class for ICV intersection (um).
//// Prefer exact W×H match; else largest-area cut that fits inside (same or rotated per fixedOri).
////////////////////////////////////////////////
static bool
findViaCutClassForIcvBbox(double icvW, double icvH, const vector<ViaCutClassRow> &rows,
                          const ViaCutClassRow *&matchedRow, double &cutW, double &cutH, ostream &log,
                          bool logMatchDetail)
{
	matchedRow = NULL;
	cutW = -1.0;
	cutH = -1.0;

	if (rows.empty())
		return false;

	const ViaCutClassRow *exactMatch = NULL;
	double exactCutW = 0.0;
	double exactCutH = 0.0;

	const ViaCutClassRow *bestFit = NULL;
	double bestCutW = 0.0;
	double bestCutH = 0.0;
	double bestArea = -1.0;

	for (size_t i = 0; i < rows.size(); ++i) {
		const ViaCutClassRow &row = rows[i];

		double orientedCutW = 0.0;
		double orientedCutH = 0.0;
		if (!tryOrientedCutClassFit(icvW, icvH, row, orientedCutW, orientedCutH))
			continue;

		if (exactMatch == NULL) {
			double eqCutW = 0.0;
			double eqCutH = 0.0;
			if (cutClassRowExactlyMatchesIcv(icvW, icvH, row, eqCutW, eqCutH)) {
				exactMatch = &row;
				exactCutW = eqCutW;
				exactCutH = eqCutH;
			}
		}

		updateLargestCutClassFit(row, orientedCutW, orientedCutH, bestFit, bestCutW, bestCutH, bestArea);
	}

	if (exactMatch != NULL) {
		matchedRow = exactMatch;
		cutW = exactCutW;
		cutH = exactCutH;
		if (logMatchDetail)
			logViaCutClassRow("matched exact", *matchedRow, icvW, icvH, cutW, cutH, log);
		return true;
	}

	if (bestFit != NULL) {
		matchedRow = bestFit;
		cutW = bestCutW;
		cutH = bestCutH;
		if (logMatchDetail)
			logViaCutClassRow("matched largest-fit", *matchedRow, icvW, icvH, cutW, cutH, log);
		return true;
	}

	if (logMatchDetail) {
		log << "-W- findViaCutClassForIcvBbox: no cut class fits icv "
		    << icvW << "x" << icvH << " um\n";
	}
	return false;
}


////////////////////////////////////////////////
//// lookupCutClassSpacingByVia — rows for ICV viaName in CutClassSpacingByVia. Empty if missing.
////////////////////////////////////////////////
static const vector<ViaCutClassRow> &
lookupCutClassSpacingByVia(const string &viaName, const CutClassSpacingByVia &cutClassSpacingByVia, ostream &log)
{
	CutClassSpacingByVia::const_iterator it = cutClassSpacingByVia.find(viaName);
	if (it == cutClassSpacingByVia.end()) {
		log << "-W- lookupCutClassSpacingByVia: no cut-class spacing for viaName \"" << viaName << "\"\n";
		return kEmptyViaCutClassRows;
	}
	return it->second;
}



////////////////////////////////////////////////
//// cutClassRowDirectionalSpacingUm — H/V/corner spacing (um) from one cut-class CSV row.
////////////////////////////////////////////////
static bool
cutClassRowDirectionalSpacingUm(const ViaCutClassRow &row, double &spaceH, double &spaceV, double &spaceCorner)
{
	spaceH = strFieldToUm(row.min_space_h);
	spaceV = strFieldToUm(row.min_space_v);
	spaceCorner = strFieldToUm(row.min_space_corner);

	return spaceH >= 0.0 && spaceV >= 0.0 && spaceCorner >= 0.0;
}



static int
lookupCutClassDirectionalSpacing(const ViaCutClassRow &row, FilteredViaCut &spacingOut, ostream &log)
{
	if (!cutClassRowDirectionalSpacingUm(row, spacingOut.min_space_h_um, spacingOut.min_space_v_um,
	                                     spacingOut.min_space_corner_um)) {
		log << "-E- lookupCutClassDirectionalSpacing: invalid spacing for viaName=" << row.via_name
		    << " cutClassName=" << row.cut_class_name << "\n";
		return 1;
	}

	spacingOut.min_spacing_um = max(max(spacingOut.min_space_h_um, spacingOut.min_space_v_um),
	                                spacingOut.min_space_corner_um);
	return 0;
}


////////////////////////////////////////////////
//// applyViaSpacingFloors — deck-specific DRC floors after CSV cut-class spacing.
//// bv0 standard cuts: ICV bv0_Vbm0ye_S_128 (OGD) / S_28 (PGD) require >= 0.25 um; CSV
//// exception sub-rules alone under-estimate density for staggered fill.
////////////////////////////////////////////////
static const double BV0_MIN_SPACE_HV_UM = 0.2500;

static void
applyViaSpacingFloors(const string &viaName, FilteredViaCut &cut)
{
	if (viaName != "bv0")
		return;

	cut.min_space_h_um = max(cut.min_space_h_um, BV0_MIN_SPACE_HV_UM);
	cut.min_space_v_um = max(cut.min_space_v_um, BV0_MIN_SPACE_HV_UM);
	cut.min_space_corner_um = max(cut.min_space_corner_um, BV0_MIN_SPACE_HV_UM);
	cut.min_spacing_um = max(max(cut.min_space_h_um, cut.min_space_v_um), cut.min_space_corner_um);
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
//// openOaDesignWrite — oaDesign::open in write mode; NULL on compatibility/OA exception.
////////////////////////////////////////////////
static oaDesign *
openOaDesignWrite(const oaScalarName &libOaName, const oaScalarName &cellOaName, const oaScalarName &viewOaName, oaViewType *maskLayoutVt)
{
	oaDesign *d = NULL;
	try {
		d = oaDesign::open(libOaName, cellOaName, viewOaName, maskLayoutVt, 'w');
	} catch (oaCompatibilityError &ex) {
		cerr << "-W- openOaDesignWrite: compatibility error: " << ex.getMsg() << "\n";
		d = NULL;
	} catch (oaException &excp) {
		cerr << "-W- openOaDesignWrite: OA exception: " << excp.getMsg() << "\n";
		d = NULL;
	}
	return d;
}






////////////////////////////////////////////////
//// bboxEdgeGapsUm — axis-aligned edge-to-edge gaps (um) between two bboxes; 0 on overlap axis.
////////////////////////////////////////////////
static void
bboxEdgeGapsUm(const Bbox &a, const Bbox &b, double &dx, double &dy)
{
	dx = max(max(b.llx - a.urx, a.llx - b.urx), 0.0);
	dy = max(max(b.lly - a.ury, a.lly - b.ury), 0.0);
}


static const double VIA_SPACING_GAP_TOL_UM = 1e-9;


////////////////////////////////////////////////
//// orientedSpacingReqDxDy — map cut-class H/V (OGD/PGD) to layout dx/dy from cut aspect.
//// Horiz cut (w >= h): V -> dx (PGD), H -> dy (OGD). Vert cut: H -> dx, V -> dy.
////////////////////////////////////////////////
static void
orientedSpacingReqDxDy(const FilteredViaCut &a, const FilteredViaCut &b, const Bbox &refBox,
                       double &reqDx, double &reqDy)
{
	const double cutW = refBox.urx - refBox.llx;
	const double cutH = refBox.ury - refBox.lly;
	const double reqH = max(a.min_space_h_um, b.min_space_h_um);
	const double reqV = max(a.min_space_v_um, b.min_space_v_um);

	if (cutW + 1e-9 >= cutH) {
		reqDx = reqV;
		reqDy = reqH;
	} else {
		reqDx = reqH;
		reqDy = reqV;
	}
}


////////////////////////////////////////////////
//// viaCutPairDirectionalSpacingOk — Step 5: H/V/corner by neighbor geometry (edge gaps dx/dy).
////////////////////////////////////////////////
static bool
viaCutPairDirectionalSpacingOk(const FilteredViaCut &a, const FilteredViaCut &b)
{
	const double isoReq = max(a.min_spacing_um, b.min_spacing_um);

	double dx = 0.0;
	double dy = 0.0;
	bboxEdgeGapsUm(a.box, b.box, dx, dy);

	if (dx < VIA_SPACING_GAP_TOL_UM && dy < VIA_SPACING_GAP_TOL_UM)
		return false;

	if (isoReq + 1e-9 >= BV0_MIN_SPACE_HV_UM) {
		double reqDx = 0.0;
		double reqDy = 0.0;
		orientedSpacingReqDxDy(a, b, a.box, reqDx, reqDy);
		if (dy < VIA_SPACING_GAP_TOL_UM)
			return dx + VIA_SPACING_GAP_TOL_UM >= reqDx;
		if (dx < VIA_SPACING_GAP_TOL_UM)
			return dy + VIA_SPACING_GAP_TOL_UM >= reqDy;

		const double reqCorner = max(a.min_space_corner_um, b.min_space_corner_um);
		const double reqCornerFloor = max(reqCorner, BV0_MIN_SPACE_HV_UM);
		const double gap = sqrt(dx * dx + dy * dy);
		return gap + VIA_SPACING_GAP_TOL_UM >= reqCornerFloor;
	}

	if (dy < VIA_SPACING_GAP_TOL_UM) {
		const double req = max(a.min_space_h_um, b.min_space_h_um);
		return dx + VIA_SPACING_GAP_TOL_UM >= req;
	}

	if (dx < VIA_SPACING_GAP_TOL_UM) {
		const double req = max(a.min_space_v_um, b.min_space_v_um);
		return dy + VIA_SPACING_GAP_TOL_UM >= req;
	}

	const double req = max(a.min_space_corner_um, b.min_space_corner_um);
	const double gap = sqrt(dx * dx + dy * dy);
	return gap + VIA_SPACING_GAP_TOL_UM >= req;
}


////////////////////////////////////////////////
//// viaCutDirectionalSpacingOkFixed — candidate vs pre-existing ICV bbox (top-level, no transform).
//// For bv0 vs existing_bv0: axis-aligned OGD/PGD; diagonal uses corner gap (not strict AND),
//// matching ICV waiver cluster — strict AND vs every existing shape blocked all MC_S_33 sites.
////////////////////////////////////////////////
static bool
viaCutDirectionalSpacingOkFixed(const FilteredViaCut &viaCut, const Bbox &fixed)
{
	double dx = 0.0;
	double dy = 0.0;
	bboxEdgeGapsUm(viaCut.box, fixed, dx, dy);

	if (dx < VIA_SPACING_GAP_TOL_UM && dy < VIA_SPACING_GAP_TOL_UM)
		return false;

	if (viaCut.min_spacing_um + 1e-9 >= BV0_MIN_SPACE_HV_UM) {
		double reqDx = 0.0;
		double reqDy = 0.0;
		orientedSpacingReqDxDy(viaCut, viaCut, viaCut.box, reqDx, reqDy);

		if (dy < VIA_SPACING_GAP_TOL_UM)
			return dx + VIA_SPACING_GAP_TOL_UM >= reqDx;

		if (dx < VIA_SPACING_GAP_TOL_UM)
			return dy + VIA_SPACING_GAP_TOL_UM >= reqDy;

		const double reqCorner = max(viaCut.min_space_corner_um, BV0_MIN_SPACE_HV_UM);
		const double gap = sqrt(dx * dx + dy * dy);
		return gap + VIA_SPACING_GAP_TOL_UM >= reqCorner;
	}

	if (dy < VIA_SPACING_GAP_TOL_UM)
		return dx + VIA_SPACING_GAP_TOL_UM >= viaCut.min_spacing_um;

	if (dx < VIA_SPACING_GAP_TOL_UM)
		return dy + VIA_SPACING_GAP_TOL_UM >= viaCut.min_spacing_um;

	const double gap = sqrt(dx * dx + dy * dy);
	return gap + VIA_SPACING_GAP_TOL_UM >= viaCut.min_spacing_um;
}



////////////////////////////////////////////////
//// filteredViaCutSpacingOk — Step 5 directional legality vs kept cuts and fixed obstacles.
////////////////////////////////////////////////
static bool
filteredViaCutSpacingOk(const FilteredViaCut &viaCut, const vector<FilteredViaCut> &kept, const vector<Bbox> &fixed)
{
	for (size_t i = 0; i < kept.size(); ++i) {
		if (!viaCutPairDirectionalSpacingOk(viaCut, kept[i]))
			return false;
	}

	for (size_t i = 0; i < fixed.size(); ++i) {
		if (!viaCutDirectionalSpacingOkFixed(viaCut, fixed[i]))
			return false;
	}

	return true;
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
//// filterViaNetCandidatesByCutClassSpacing — match ICV intersection to cut class; centered cut bboxes
//// with per-row min_spacing_um from matched cut class. false if none kept.
////////////////////////////////////////////////
static bool
filterViaNetCandidatesByCutClassSpacing(const vector<ViaCutClassRow> &cutClassRows, oaUInt4 dbuPerUU,
                                        const ViaNetCandidateBuckets &candidatesByNet, size_t inputCount,
                                        ViaNetFilteredBuckets &filteredByNet, size_t &keptCount, ostream &log)
{
	keptCount = 0;
	size_t skippedCount = 0;
	double minSpacingSeen = -1.0;
	double maxSpacingSeen = -1.0;

	filteredByNet.clear();

	for (ViaNetCandidateBuckets::const_iterator netIt = candidatesByNet.begin(); netIt != candidatesByNet.end(); ++netIt) {
		vector<FilteredViaCut> cuts;
		cuts.reserve(netIt->second.size());

		for (size_t j = 0; j < netIt->second.size(); ++j) {
			const Bbox &icv = netIt->second[j];

			const double icvW = fabs(icv.urx - icv.llx);
			const double icvH = fabs(icv.ury - icv.lly);

			const ViaCutClassRow *matchedRow = NULL;
			double cutW = -1.0;
			double cutH = -1.0;

			if (!findViaCutClassForIcvBbox(icvW, icvH, cutClassRows, matchedRow, cutW, cutH, log, false)) {
				skippedCount++;
				continue;
			}

			double minSpacingUm = -1.0;
			FilteredViaCut filteredCut;
			if (lookupCutClassDirectionalSpacing(*matchedRow, filteredCut, log) != 0) {
				skippedCount++;
				continue;
			}
			applyViaSpacingFloors(matchedRow->via_name, filteredCut);
			minSpacingUm = filteredCut.min_spacing_um;

			double viaX_ll = 0.0, viaX_ur = 0.0, viaY_ll = 0.0, viaY_ur = 0.0;
			oaCoord viaX_ll_dbu = 0, viaX_ur_dbu = 0, viaY_ll_dbu = 0, viaY_ur_dbu = 0;

			centerViaCutInIcvBox(icv.llx, icv.lly, icv.urx, icv.ury, cutW, cutH, dbuPerUU,
			                     viaX_ll, viaX_ur, viaY_ll, viaY_ur,
			                     viaX_ll_dbu, viaX_ur_dbu, viaY_ll_dbu, viaY_ur_dbu);

			filteredCut.net = netIt->first;
			filteredCut.box = Bbox{viaX_ll, viaY_ll, viaX_ur, viaY_ur};
			cuts.push_back(filteredCut);
			keptCount++;

			minSpacingSeen = (minSpacingSeen < 0.0) ? minSpacingUm : min(minSpacingSeen, minSpacingUm);
			maxSpacingSeen = max(maxSpacingSeen, minSpacingUm);
		}

		if (!cuts.empty())
			filteredByNet[netIt->first] = cuts;
	}

	log << "-I- filterViaNetCandidatesByCutClassSpacing: kept=" << keptCount << " of " << inputCount
	    << " icv intersections (skipped=" << skippedCount << ")";
	if (keptCount > 0) {
		log << " spacingUm=" << fixed << setprecision(4) << minSpacingSeen
		    << ".." << maxSpacingSeen << " (max H/V/corner per matched cut class)";
	}
	log << "\n\n";

	return keptCount > 0;
}



static void
buildNetOrderForWaterFill(const vector<string> &configuredNets, const ViaNetFilteredBuckets &candidatesByNet, vector<string> &netOrder)
{
	netOrder.clear();

	for (size_t i = 0; i < configuredNets.size(); ++i) {
		if (candidatesByNet.find(configuredNets[i]) == candidatesByNet.end())
			continue;
		netOrder.push_back(configuredNets[i]);
	}
}



////////////////////////////////////////////////
//// ViaColumn — one net's vertical strap of candidate cuts: quantized center-x key, x (um), net,
//// and how many candidate cuts fall in it.
////////////////////////////////////////////////
static const double VIA_COLUMN_QUANTUM_UM = 0.005;

struct ViaColumn {
	long key;
	double x;
	string net;
	size_t count;
};












////////////////////////////////////////////////
//// NetBox — one candidate cut tagged with its net (index into netOrder).
////////////////////////////////////////////////
struct NetBox {
	FilteredViaCut cut;
	size_t netIdx;
};




////////////////////////////////////////////////
//// filteredViaCutLessByXThenY — column-major order: center-x then center-y. Processing candidates
//// column-by-column (instead of row-by-row) ensures every via column receives a staggered set of
//// cuts, so no whole column is skipped by the checkerboard mutual-exclusion.
////////////////////////////////////////////////
static bool
filteredViaCutLessByXThenY(const FilteredViaCut &a, const FilteredViaCut &b)
{
	const double ax = (a.box.llx + a.box.urx) * 0.5;
	const double bx = (b.box.llx + b.box.urx) * 0.5;
	if (ax < bx - 1e-9)
		return true;
	if (ax > bx + 1e-9)
		return false;

	const double ay = (a.box.lly + a.box.ury) * 0.5;
	const double by = (b.box.lly + b.box.ury) * 0.5;
	return ay < by;
}


////////////////////////////////////////////////
//// VIA_FILL_TILE_WIDTH_UM / VIA_FILL_TILE_HEIGHT_UM — size (µm) of the 2D tile over which GND/VDD
//// placement is balanced. Balancing per tile keeps each net evenly spread in both X and Y so no
//// tile is hogged by one net (which otherwise forms solid blocks that shut the other net out via
//// the 0.172µm checkerboard conflict). Smaller tiles = more homogeneous (typically fewer total).
////////////////////////////////////////////////
static const double VIA_FILL_TILE_WIDTH_UM = 2.0;
static const double VIA_FILL_TILE_HEIGHT_UM = 2.0;


////////////////////////////////////////////////
//// applyColumnRowStride — keep every `stride`-th cut per column (grouped by exact center-x), sorted
//// by center-y. Column phase is staggered by column rank so neighboring columns interleave in Y.
////////////////////////////////////////////////
static void
applyColumnRowStride(vector<FilteredViaCut> &cands, size_t stride)
{
	if (stride <= 1)
		return;

	map<long, vector<size_t> > byCol;
	for (size_t i = 0; i < cands.size(); ++i) {
		const double cx = (cands[i].box.llx + cands[i].box.urx) * 0.5;
		byCol[llround(cx * 1000.0)].push_back(i);
	}

	vector<FilteredViaCut> out;
	out.reserve(cands.size() / stride + 1);

	size_t rank = 0;
	for (map<long, vector<size_t> >::iterator it = byCol.begin(); it != byCol.end(); ++it, ++rank) {
		vector<size_t> &idxs = it->second;
		sort(idxs.begin(), idxs.end(), [&](size_t a, size_t b) {
			return (cands[a].box.lly + cands[a].box.ury) < (cands[b].box.lly + cands[b].box.ury);
		});
		const size_t phase = rank % stride;
		for (size_t pos = 0; pos < idxs.size(); ++pos)
			if (pos % stride == phase)
				out.push_back(cands[idxs[pos]]);
	}

	cands.swap(out);
}


////////////////////////////////////////////////
//// viaCutTileKey — 2D tile id (floor(cx/W), floor(cy/H)) for a cut center.
////////////////////////////////////////////////
static pair<long, long>
viaCutTileKey(const FilteredViaCut &cut)
{
	const double cx = (cut.box.llx + cut.box.urx) * 0.5;
	const double cy = (cut.box.lly + cut.box.ury) * 0.5;
	return make_pair(static_cast<long>(floor(cx / VIA_FILL_TILE_WIDTH_UM)),
	                 static_cast<long>(floor(cy / VIA_FILL_TILE_HEIGHT_UM)));
}


////////////////////////////////////////////////
//// waterFillSparseFilterByNet — homogeneous round-robin greedy. Candidates are split into 2D tiles
//// (VIA_FILL_TILE_WIDTH_UM x VIA_FILL_TILE_HEIGHT_UM); each tile is filled with a lagging-net
//// round-robin using PER-TILE counts, so GND/VDD stay balanced in every tile (no tile hogged by one
//// net, no solid single-net blocks). Per-net queues sorted by center-y then center-x. Spacing uses
//// directional H/V plus corner gap for diagonals (bv0), vs kept cuts (all nets) and existing_bv0.
////////////////////////////////////////////////
static void
waterFillSparseFilterByNet(const vector<string> &netOrder, const ViaNetFilteredBuckets &candidatesByNet, const vector<Bbox> &fixedViaObstacles, vector<FilteredViaCut> &keptOut, map<string, size_t> &placedByNet, size_t rowStride, ostream &log)
{
	keptOut.clear();
	placedByNet.clear();

	const size_t N = netOrder.size();
	for (size_t i = 0; i < N; ++i)
		placedByNet[netOrder[i]] = 0;

	size_t totalCandidates = 0;
	double minSpacingSeen = -1.0;
	double maxSpacingSeen = -1.0;

	// Per net: candidates bucketed by 2D tile, each tile's list Y-then-X sorted.
	typedef pair<long, long> TileKey;
	vector<map<TileKey, vector<FilteredViaCut> > > byTile(N);
	set<TileKey> tileIds;

	for (size_t n = 0; n < N; ++n) {
		vector<FilteredViaCut> q = candidatesByNet.at(netOrder[n]);
		totalCandidates += q.size();
		// column-major so every via column gets a staggered set of cuts (no whole column skipped)
		sort(q.begin(), q.end(), filteredViaCutLessByXThenY);
		// optional per-column row thinning for a more uniform mesh (VIA_FILL_ROW_STRIDE)
		applyColumnRowStride(q, rowStride);

		for (size_t i = 0; i < q.size(); ++i) {
			minSpacingSeen = (minSpacingSeen < 0.0) ? q[i].min_spacing_um : min(minSpacingSeen, q[i].min_spacing_um);
			maxSpacingSeen = max(maxSpacingSeen, q[i].min_spacing_um);

			const TileKey tk = viaCutTileKey(q[i]);
			byTile[n][tk].push_back(q[i]);
			tileIds.insert(tk);
		}
	}

	// Fill each tile; within a tile balance nets by per-tile placed count.
	for (set<TileKey>::const_iterator tit = tileIds.begin(); tit != tileIds.end(); ++tit) {
		const TileKey tile = *tit;

		vector<size_t> nextIdx(N, 0);
		vector<size_t> placedInTile(N, 0);

		vector<size_t> netIdx(N);
		for (size_t i = 0; i < N; ++i)
			netIdx[i] = i;

		bool progress = true;
		while (progress) {
			progress = false;

			// lagging net (fewest placed in this tile) first
			sort(netIdx.begin(), netIdx.end(), [&](size_t a, size_t b) {
				return placedInTile[a] < placedInTile[b];
			});

			for (size_t k = 0; k < netIdx.size(); ++k) {
				const size_t n = netIdx[k];

				map<TileKey, vector<FilteredViaCut> >::const_iterator lb = byTile[n].find(tile);
				if (lb == byTile[n].end())
					continue;
				const vector<FilteredViaCut> &lst = lb->second;

				while (nextIdx[n] < lst.size()) {
					const FilteredViaCut &candidate = lst[nextIdx[n]++];
					if (filteredViaCutSpacingOk(candidate, keptOut, fixedViaObstacles)) {
						keptOut.push_back(candidate);
						placedByNet[netOrder[n]]++;
						placedInTile[n]++;
						progress = true;
						break;
					}
				}
			}
		}
	}

	log << "-I- waterFillSparseFilterByNet: kept=" << keptOut.size()
	    << " of " << totalCandidates << " (per-tile balanced round-robin, tileUm="
	    << fixed << setprecision(2) << VIA_FILL_TILE_WIDTH_UM << "x" << VIA_FILL_TILE_HEIGHT_UM
	    << ", rowStride=" << rowStride
	    << ", directional+corner spacing) spacingUm=" << setprecision(4)
	    << minSpacingSeen << ".." << maxSpacingSeen << "\n";

	for (size_t i = 0; i < netOrder.size(); ++i)
		log << "-I-   placed net=" << netOrder[i] << " count=" << placedByNet[netOrder[i]] << "\n";

	log << "\n";
}











////////////////////////////////////////////////
//// logPlacedViaCutBbox — verbose dump of one placed cut (um bbox + center).
////////////////////////////////////////////////
static void
logPlacedViaCutBbox(const string &viaName, size_t index, const FilteredViaCut &cut, ostream &log)
{
	const Bbox &box = cut.box;
	const double cx = (box.llx + box.urx) * 0.5;
	const double cy = (box.lly + box.ury) * 0.5;
	const double w = box.urx - box.llx;
	const double h = box.ury - box.lly;

	log << "-I-     [" << index << "] net=" << cut.net
	    << " ll=(" << fixed << setprecision(4) << box.llx << "," << box.lly << ")"
	    << " ur=(" << box.urx << "," << box.ury << ")"
	    << " center=(" << cx << "," << cy << ")"
	    << " size=" << w << "x" << h << " um"
	    << " via=" << viaName << "\n";
}


////////////////////////////////////////////////
//// placeKeptViaCuts — PLACE: oaRect::create for each kept cut bbox (um → DBU).
//// Verbose: log each placed cut bbox (um) after successful oaRect::create.
////////////////////////////////////////////////
static size_t
placeKeptViaCuts(oaBlock *viaContainer, oaLayerNum layerNum, oaPurposeNum purposeNum, oaUInt4 dbuPerUU, const string &viaName, const vector<FilteredViaCut> &keptCandidates, vector<PlacedViaRect> &placedOut, bool verbose, ostream &log)
{
	size_t placedCount = 0;

	if (verbose && !keptCandidates.empty())
		log << "-I- placeKeptViaCuts verbose: via=" << viaName << " cut coordinates (um):\n";

	for (size_t i = 0; i < keptCandidates.size(); ++i) {
		const Bbox &viaCut = keptCandidates[i].box;

		oaCoord llx_dbu = static_cast<oaCoord>(llround(viaCut.llx * static_cast<double>(dbuPerUU)));
		oaCoord lly_dbu = static_cast<oaCoord>(llround(viaCut.lly * static_cast<double>(dbuPerUU)));
		oaCoord urx_dbu = static_cast<oaCoord>(llround(viaCut.urx * static_cast<double>(dbuPerUU)));
		oaCoord ury_dbu = static_cast<oaCoord>(llround(viaCut.ury * static_cast<double>(dbuPerUU)));

		try {
			oaRect::create(viaContainer, layerNum, purposeNum, oaBox(llx_dbu, lly_dbu, urx_dbu, ury_dbu));
			placedCount++;
			placedOut.push_back(PlacedViaRect{viaName, keptCandidates[i].net, viaCut});
			if (verbose)
				logPlacedViaCutBbox(viaName, placedCount - 1, keptCandidates[i], log);
		} catch (oaException &ex) {
			log << "-W- placeKeptViaCuts: via=" << viaName << " [" << i << "] oaRect::create failed: " << ex.getMsg() << "\n";
		}
	}

	log << "-I- placeKeptViaCuts: via=" << viaName << " placed=" << placedCount
	    << " of " << keptCandidates.size() << "\n\n";

	return placedCount;
}


////////////////////////////////////////////////
//// writeAddedViasErr — dump all created via cuts to a Calibre-RDB-style .rdb file (bboxes in DBU).
//// Header: "<cell> <precision(dbuPerUU)>". One rule block per via+net (e.g. rule_bv0_GND, rule_bv0_VDD),
//// in selectedVias order then first-seen net order. Matches calviainsert via_ratio.rdb layout:
////   rule_<viaName>_<net>
////   <n> <n> 1 <date>
////   IL: <viaName>_<net>
////   p 1 4
////   CN <cell> 1 0 0 1 0 0 1                (placement record, once after first result)
////   <llx lly> / <urx lly> / <urx ury> / <llx ury>   (CCW rectangle, DBU)
////   p 2 4 / <4 vertices> ...
////////////////////////////////////////////////
static void
writeAddedViasErr(const string &errPath, const string &cell, oaUInt4 dbuPerUU, const vector<string> &selectedVias, const vector<PlacedViaRect> &placed, ostream &log)
{
	ofstream fout(errPath.c_str());
	if (!fout) {
		log << "-W- writeAddedViasErr: cannot open " << errPath << " for write\n";
		return;
	}

	char datebuf[64];
	time_t now = time(NULL);
	struct tm *lt = localtime(&now);
	strftime(datebuf, sizeof(datebuf), "%b %e %H:%M:%S %Y", lt);

	fout << cell << " " << dbuPerUU << "\n";

	size_t totalWritten = 0;

	// pre-bucket placed rects by (via_name, net) — avoids O(N²) scan per via+net pair
	typedef pair<string, string> ViaNetKey;
	map<ViaNetKey, vector<const Bbox *> > placedByViaNet;
	map<string, vector<string> > netOrderByVia;
	for (size_t i = 0; i < placed.size(); ++i) {
		const ViaNetKey key(placed[i].via_name, placed[i].net);
		if (placedByViaNet.find(key) == placedByViaNet.end())
			netOrderByVia[placed[i].via_name].push_back(placed[i].net);
		placedByViaNet[key].push_back(&placed[i].box);
	}

	for (size_t vi = 0; vi < selectedVias.size(); ++vi) {
		const string &viaName = selectedVias[vi];

		const vector<string> &nets = netOrderByVia[viaName];

		for (size_t ni = 0; ni < nets.size(); ++ni) {
			const string &net = nets[ni];

			const vector<const Bbox *> &boxes = placedByViaNet[ViaNetKey(viaName, net)];

			if (boxes.empty())
				continue;

			const string checkName = viaName + "_" + net;
			fout << "rule_" << checkName << "\n";
			fout << boxes.size() << " " << boxes.size() << " 1 " << datebuf << "\n";
			fout << "IL: " << checkName << "\n";

			for (size_t i = 0; i < boxes.size(); ++i) {
				const Bbox &b = *boxes[i];
				const long long llx = llround(b.llx * static_cast<double>(dbuPerUU));
				const long long lly = llround(b.lly * static_cast<double>(dbuPerUU));
				const long long urx = llround(b.urx * static_cast<double>(dbuPerUU));
				const long long ury = llround(b.ury * static_cast<double>(dbuPerUU));

				fout << "p " << (i + 1) << " 4\n";
				if (i == 0)
					fout << "CN " << cell << " 1 0 0 1 0 0 1\n";
				fout << llx << " " << lly << "\n";
				fout << urx << " " << lly << "\n";
				fout << urx << " " << ury << "\n";
				fout << llx << " " << ury << "\n";
			}

			totalWritten += boxes.size();
		}
	}

	fout.close();

	log << "-I- writeAddedViasErr: wrote " << totalWritten << " added-via rect(s) to " << errPath << "\n\n";
}


////////////////////////////////////////////////
//// fillViasNetsContainerMain — generateViasAndPlaceMain-style OA open/close
//// Only opens vias_container_cell in write mode, saves, and closes.
//// No top-level cell open/insert here.
////////////////////////////////////////////////
static int
fillViasNetsContainerMain(const string &cellName, const string &libName, const string &nets, const string &select_cds_vias, const string &vias_container_cell, const CutClassSpacingByVia &cutClassSpacingByVia, const vector<AvailableViaIntersectionGroup> &viaIntersectionGroups, const vector<ExistingViaGroup> &existingViaGroups, const string &added_vias_err, size_t rowStride, bool verbose, ostream &log)
{
	vector<string> configuredNets;
	parseCommaSeparatedNets(nets, configuredNets);

	oaDesign *generated_cvId = NULL;
	oaBlock *viaContainer = NULL;
	oaUInt4 dbuPerUU = 0;
	if (openViasContainerDesign(libName, vias_container_cell, generated_cvId, viaContainer, dbuPerUU, log) != 0)
		return 1;

	vector<string> selectedVias;
	parseCommaSeparatedNets(select_cds_vias, selectedVias);

	vector<PlacedViaRect> placedRects;

	for (size_t vi = 0; vi < selectedVias.size(); ++vi) {
		const string &viaName = selectedVias[vi];
		const vector<ViaCutClassRow> &cutClassRows = lookupCutClassSpacingByVia(viaName, cutClassSpacingByVia, log);
		if (cutClassRows.empty())
			continue;

		oaLayerNum layerNum = 0;
		oaPurposeNum purposeNum = 0;
		if (!resolveCdsViaVirLppOrSkip(generated_cvId, viaName, layerNum, purposeNum, log))
			continue;

		ViaNetCandidateBuckets candidatesByNet;
		size_t candidateBoxCount = 0;
		if (!collectViaNetCandidateBuckets(viaName, viaIntersectionGroups, candidatesByNet, candidateBoxCount, log))
			continue;

		ViaNetFilteredBuckets filteredByNet;
		size_t filteredCount = 0;
		if (!filterViaNetCandidatesByCutClassSpacing(cutClassRows, dbuPerUU, candidatesByNet, candidateBoxCount,
		                                             filteredByNet, filteredCount, log))
			continue;

		vector<string> netOrder;
		buildNetOrderForWaterFill(configuredNets, filteredByNet, netOrder);

		vector<Bbox> fixedViaObstacles;
		collectExistingBoxesForVia(viaName, existingViaGroups, fixedViaObstacles);

		vector<FilteredViaCut> keptFiltered;
		map<string, size_t> placedByNet;
		waterFillSparseFilterByNet(netOrder, filteredByNet, fixedViaObstacles, keptFiltered, placedByNet, rowStride, log);

		placeKeptViaCuts(viaContainer, layerNum, purposeNum, dbuPerUU, viaName, keptFiltered, placedRects, verbose, log);
	}

	if (!added_vias_err.empty())
		writeAddedViasErr(added_vias_err, cellName, dbuPerUU, selectedVias, placedRects, log);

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
	cerr << "  -S, --select_cds_vias        CDS via names (comma or space separated)" << endl;
	cerr << "  -B, --vias_container_cell    vias container cell name" << endl;
	cerr << "  -E, --icv_layout_errors      path to <cell>.LAYOUT_ERRORS for the net" << endl;
	cerr << "  -G, --vias_sizes_info  vias_cutclass_spacing.csv (viaName cutClassName cutWidth cutHeight fixedOri minSpaceH/V/Corner … group notes)" << endl;
	cerr << "  -R, --row_stride             per-column row stride (default 1 = dense; N keeps every Nth row per column, staggered)" << endl;
	cerr << "  -v, --verbose                verbose CSV load + placed cut bbox coordinates (um) in log" << endl;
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
parseArgs(int argc, char *argv[], string &run_area, string &cell, string &dst_lib, string &nets, string &select_cds_vias, string &vias_container_cell, string &icv_layout_errors, string &vias_sizes_info, size_t &rowStride, bool &verbose)
{
	static struct option long_options[] = {
		{"help",                  no_argument,       0, 'h'},
		{"run_area",              required_argument, 0, 'A'},
		{"cell",                  required_argument, 0, 'C'},
		{"dst_lib",               required_argument, 0, 'L'},
		{"nets",                  required_argument, 0, 'N'},
		{"select_cds_vias",       required_argument, 0, 'S'},
		{"vias_container_cell",   required_argument, 0, 'B'},
		{"icv_layout_errors",     required_argument, 0, 'E'},
		{"vias_sizes_info", required_argument, 0, 'G'},
		{"row_stride",            required_argument, 0, 'R'},
		{"verbose",               no_argument,       0, 'v'},
		{0, 0, 0, 0}
	};

	int c;
	int option_index = 0;

	while ((c = getopt_long(argc, argv, "hA:C:L:N:S:B:E:G:R:v", long_options, &option_index)) != -1) {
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
		case 'R': {
			const long v = atol(optarg);
			rowStride = (v >= 1) ? static_cast<size_t>(v) : 1;
			break;
		}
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
logWorkflowArgs(const string &run_area, const string &cell, const string &dst_lib, const string &nets, const string &select_cds_vias, const string &vias_container_cell, const string &icv_layout_errors, const string &vias_sizes_info, ostream &log)
{
	log << "===== workflow string arguments =====\n\n";
	log << "run_area=" << run_area << "\n\n";
	log << "cell=" << cell << "\n\n";
	log << "dst_lib=" << dst_lib << "\n\n";
	log << "nets=" << nets << "\n\n";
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

	if (llx > urx || lly > ury)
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
loadInfoAndFillContainer(const string &cell, const string &dst_lib, const string &nets, const string &select_cds_vias, const string &vias_container_cell, const string &icv_layout_errors, const string &vias_sizes_info, size_t rowStride, bool verbose, ostream &log)
{
	CutClassSpacingByVia cutClassSpacingByVia;
	if (loadAllViaCutClassSpacing(vias_sizes_info, cutClassSpacingByVia, verbose, log) != 0)
		return 1;

	// parseIcvLayoutErrorsViaGroups — candidate via intersection bboxes from LAYOUT_ERRORS.
	vector<AvailableViaIntersectionGroup> viaIntersectionGroups;
	if (parseIcvLayoutErrorsViaGroups(icv_layout_errors, viaIntersectionGroups, log) != 0)
		return 1;

	// parseIcvLayoutErrorsExistingVias — pre-existing via bboxes (fixed obstacles).
	vector<ExistingViaGroup> existingViaGroups;
	if (parseIcvLayoutErrorsExistingVias(icv_layout_errors, existingViaGroups, log) != 0)
		return 1;

	// added-vias .rdb path: <dir of LAYOUT_ERRORS>/<cell>_added_vias.rdb
	string errDir = ".";
	const size_t slashPos = icv_layout_errors.find_last_of('/');
	if (slashPos != string::npos)
		errDir = icv_layout_errors.substr(0, slashPos);
	const string added_vias_err = errDir + "/" + cell + "_added_vias.rdb";

	if (fillViasNetsContainerMain(cell, dst_lib, nets, select_cds_vias, vias_container_cell, cutClassSpacingByVia, viaIntersectionGroups, existingViaGroups, added_vias_err, rowStride, verbose, log) != 0)
		return 1;

	return 0;
}


////////////////////////////////////////////////
//// main
////////////////////////////////////////////////
int
main(int argc, char *argv[])
{
	string run_area, cell, dst_lib, nets, select_cds_vias, vias_container_cell, icv_layout_errors, vias_sizes_info, wsArea, logFile;

	bool verbose = false;
	size_t rowStride = 1;

	if (argc <= 1) {
		Usage(argv[0]);
		return 1;
	}

	if (parseArgs(argc, argv, run_area, cell, dst_lib, nets, select_cds_vias, vias_container_cell, icv_layout_errors, vias_sizes_info, rowStride, verbose) == PARSE_ARGS_HELP) {
		return 0;
	}

	if (run_area.empty() || cell.empty() || dst_lib.empty()
	    || nets.empty() || select_cds_vias.empty() || vias_container_cell.empty() || icv_layout_errors.empty() || vias_sizes_info.empty()) {
		cerr << "-E- all of --run_area --cell --dst_lib --nets --select_cds_vias --vias_container_cell --icv_layout_errors --vias_sizes_info are required" << endl;
		Usage(argv[0]);
		return 1;
	}

	const char *wsAreaEnv = getenv("WSAREA");
	wsArea = wsAreaEnv ? wsAreaEnv : "";

	if (wsArea.empty()) {
		cerr << "-E- environment variable WSAREA is not set" << endl;
		return 1;
	}

	logFile = wsArea + "/" + getProgBaseName(string(argv[0])) + "_" + cell + "_" + nets + ".log";

	LogTee logTee(logFile);
	ostream &log = logTee.log;

	logWorkflowArgs(run_area, cell, dst_lib, nets, select_cds_vias, vias_container_cell, icv_layout_errors, vias_sizes_info, log);

	initOaAndLibs(wsArea, log);

	if (loadInfoAndFillContainer(cell, dst_lib, nets, select_cds_vias, vias_container_cell, icv_layout_errors, vias_sizes_info, rowStride, verbose, log) != 0)
		return 1;

	cout << "see logfile " << logFile << endl << endl;
	cout << "Finished..." << endl;

	return 0;
}
