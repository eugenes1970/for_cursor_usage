#include <algorithm>
#include <cstdlib>
#include <cmath>
#include <getopt.h>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <set>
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
	double min_space_h_um;
	double min_space_v_um;
	double min_space_corner_um;
	double min_spacing_um;
};


typedef map<string, vector<FilteredViaCut> > ViaNetFilteredBuckets;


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
//// umToDbu — convert microns to DBU (round-to-nearest).
////////////////////////////////////////////////
static inline oaCoord
umToDbu(double um, oaUInt4 dbuPerUU)
{
	return static_cast<oaCoord>(llround(um * static_cast<double>(dbuPerUU)));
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

	viaX_ll_dbu = umToDbu(viaX_ll, dbuPerUU);
	viaX_ur_dbu = umToDbu(viaX_ur, dbuPerUU);
	viaY_ll_dbu = umToDbu(viaY_ll, dbuPerUU);
	viaY_ur_dbu = umToDbu(viaY_ur, dbuPerUU);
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
//// openOaDesignRead — oaDesign::open in read mode; NULL on compatibility/OA exception.
////////////////////////////////////////////////
static oaDesign *
openOaDesignRead(const oaScalarName &libOaName, const oaScalarName &cellOaName, const oaScalarName &viewOaName, oaViewType *maskLayoutVt)
{
	oaDesign *d = NULL;
	try {
		d = oaDesign::open(libOaName, cellOaName, viewOaName, maskLayoutVt, 'r');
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
//// collectExistingViaRectsFromTopCell — pre-placed via drawing rects on top cell (fixed obstacles).
////////////////////////////////////////////////
static void
collectExistingViaRectsFromTopCell(const string &libName, const string &cellName, oaLayerNum layerNum, oaPurposeNum purposeNum, oaUInt4 dbuPerUU, vector<Bbox> &outBoxes, ostream &log)
{
	outBoxes.clear();

	if (dbuPerUU == 0) {
		log << "-W- collectExistingViaRectsFromTopCell: dbuPerUU=0, skipping (cannot convert DBU to um)\n\n";
		return;
	}

	oaNativeNS oaNs;
	oaScalarName libOaName(oaNs, libName.c_str());
	oaScalarName cellOaName(oaNs, cellName.c_str());
	oaScalarName viewOaName(oaNs, "layout");
	oaViewType *maskLayoutVt = oaViewType::get(oaReservedViewType(oacMaskLayout));

	oaDesign *design = openOaDesignRead(libOaName, cellOaName, viewOaName, maskLayoutVt);
	if (!design) {
		log << "-W- collectExistingViaRectsFromTopCell: cannot open " << libName << "/" << cellName << "/layout (read)\n\n";
		return;
	}

	oaBlock *block = design->getTopBlock();
	if (!block) {
		design->close();
		return;
	}

	const double dbu = static_cast<double>(dbuPerUU);
	size_t count = 0;

	oaIter<oaShape> shapeIter(block->getShapes());
	while (oaShape *shape = shapeIter.getNext()) {
		if (shape->getType() != oacRectType)
			continue;

		oaRect *rect = static_cast<oaRect *>(shape);
		if (rect->getLayerNum() != layerNum || rect->getPurposeNum() != purposeNum)
			continue;

		oaBox b;
		rect->getBBox(b);

		Bbox um;
		um.llx = static_cast<double>(b.left()) / dbu;
		um.lly = static_cast<double>(b.bottom()) / dbu;
		um.urx = static_cast<double>(b.right()) / dbu;
		um.ury = static_cast<double>(b.top()) / dbu;
		outBoxes.push_back(um);
		count++;
	}

	design->close();

	log << "-I- collectExistingViaRectsFromTopCell: " << count
	    << " existing via rects on top cell " << cellName << "\n\n";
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
//// gapMeetsReq — true when gap + tolerance satisfies the required spacing.
////////////////////////////////////////////////
static inline bool
gapMeetsReq(double gap, double req)
{
	return gap + VIA_SPACING_GAP_TOL_UM >= req;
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
			return gapMeetsReq(dx, reqDx);
		if (dx < VIA_SPACING_GAP_TOL_UM)
			return gapMeetsReq(dy, reqDy);
		// Diagonal: use corner distance (actual DRC rule), not AND of both axes.
		const double reqCorner = max(a.min_space_corner_um, b.min_space_corner_um);
		return gapMeetsReq(sqrt(dx * dx + dy * dy), reqCorner);
	}

	if (dy < VIA_SPACING_GAP_TOL_UM) {
		const double req = max(a.min_space_h_um, b.min_space_h_um);
		return gapMeetsReq(dx, req);
	}

	if (dx < VIA_SPACING_GAP_TOL_UM) {
		const double req = max(a.min_space_v_um, b.min_space_v_um);
		return gapMeetsReq(dy, req);
	}

	const double req = max(a.min_space_corner_um, b.min_space_corner_um);
	const double gap = sqrt(dx * dx + dy * dy);
	return gapMeetsReq(gap, req);
}


////////////////////////////////////////////////
//// viaCutDirectionalSpacingOkFixed — candidate vs pre-existing bbox (no cut-class row): use candidate max.
////////////////////////////////////////////////
static bool
viaCutDirectionalSpacingOkFixed(const FilteredViaCut &viaCut, const Bbox &fixed)
{
	FilteredViaCut fixedCut = viaCut;
	fixedCut.box = fixed;
	return viaCutPairDirectionalSpacingOk(viaCut, fixedCut);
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
			FilteredViaCut filteredCut = {};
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


////////////////////////////////////////////////
//// buildNetOrderForWaterFill — --nets order for nets that have candidates (ICV nets match configuredNets).
////////////////////////////////////////////////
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
//// viaColumnKey — quantized center-x key for a cut (shared by column build and the fill-loop guard).
////////////////////////////////////////////////
static long
viaColumnKey(const Bbox &box)
{
	const double cx = (box.llx + box.urx) * 0.5;
	return static_cast<long>(llround(cx / VIA_COLUMN_QUANTUM_UM));
}





////////////////////////////////////////////////
//// buildViaColumnsFiltered — buildViaColumns for post-cut-class FilteredViaCut buckets.
////////////////////////////////////////////////
static void
buildViaColumnsFiltered(const vector<string> &netOrder, const ViaNetFilteredBuckets &candidatesByNet, vector<ViaColumn> &columns, size_t &totalCandidates)
{
	columns.clear();
	totalCandidates = 0;

	for (size_t n = 0; n < netOrder.size(); ++n) {
		const vector<FilteredViaCut> &cands = candidatesByNet.at(netOrder[n]);
		totalCandidates += cands.size();

		map<long, size_t> countByKey;
		for (size_t i = 0; i < cands.size(); ++i)
			countByKey[viaColumnKey(cands[i].box)]++;

		for (map<long, size_t>::const_iterator it = countByKey.begin(); it != countByKey.end(); ++it) {
			ViaColumn col;
			col.key = it->first;
			col.x = static_cast<double>(it->first) * VIA_COLUMN_QUANTUM_UM;
			col.net = netOrder[n];
			col.count = it->second;
			columns.push_back(col);
		}
	}
}


////////////////////////////////////////////////
//// sortViaColumnsByX — stable insertion sort of columns left-to-right by key (tiny column count).
////////////////////////////////////////////////
static void
sortViaColumnsByX(vector<ViaColumn> &columns)
{
	for (size_t i = 1; i < columns.size(); ++i) {
		ViaColumn cur = columns[i];
		size_t j = i;
		while (j > 0 && columns[j - 1].key > cur.key) {
			columns[j] = columns[j - 1];
			--j;
		}
		columns[j] = cur;
	}
}



////////////////////////////////////////////////
//// viaColumnMinCenterGapUm — minimum center-to-center x for same-row cuts (edge gap >= reqH).
////////////////////////////////////////////////
static double
viaColumnMinCenterGapUm(const FilteredViaCut &spacingRep, const Bbox &cutBox)
{
	const double cutW = cutBox.urx - cutBox.llx;
	if (cutW <= 0.0)
		return 0.0;

	double reqDx = 0.0;
	double reqDy = 0.0;
	orientedSpacingReqDxDy(spacingRep, spacingRep, cutBox, reqDx, reqDy);
	(void)reqDy;

	return cutW + reqDx;
}


////////////////////////////////////////////////
//// viaColumnSwitchDeadband — placed-via imbalance allowed before switching nets, as
//// VIA_FILL_BAND_COLUMNS columns worth of vias. Larger = fewer net switches = higher total fill
//// (each switch costs one column on the column path), at the cost of coarser GND/VDD interleaving.
////////////////////////////////////////////////
static size_t
viaColumnSwitchDeadband(size_t totalCandidates, size_t numColumns)
{
	const size_t VIA_FILL_BAND_COLUMNS = 20;

	if (numColumns == 0)
		return 1;

	const size_t avgColVias = (totalCandidates + numColumns / 2) / numColumns;
	const size_t deadband = avgColVias * VIA_FILL_BAND_COLUMNS;

	return (deadband < 1) ? 1 : deadband;
}


////////////////////////////////////////////////
//// selectFillableColumnKeys — greedy left-to-right pick of non-adjacent columns; a contested column
//// goes to the lagging net (weighted by column size) once it falls behind by more than deadband.
////////////////////////////////////////////////
static void
selectFillableColumnKeys(const vector<ViaColumn> &columns, double colMinGap, size_t switchDeadbandVias, set<long> &fillableKeys)
{
	map<string, size_t> ownedVias;
	double lastFilledX = -1e30;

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
		    && ownedVias[columns[i].net] >= ownedVias[columns[i + 1].net] + switchDeadbandVias) {
			pick = i + 1;
		}

		fillableKeys.insert(columns[pick].key);
		ownedVias[columns[pick].net] += columns[pick].count;
		lastFilledX = columns[pick].x;
		i = pick + 1;
	}
}



////////////////////////////////////////////////
//// selectFillableViaColumnsFiltered — spacing-aware column pre-pass for filtered cut buckets.
////////////////////////////////////////////////
static void
selectFillableViaColumnsFiltered(const vector<string> &netOrder, const ViaNetFilteredBuckets &candidatesByNet,
                                 const FilteredViaCut &spacingRep, const Bbox &cutBox, set<long> &fillableKeys)
{
	fillableKeys.clear();

	vector<ViaColumn> columns;
	size_t totalCandidates = 0;
	buildViaColumnsFiltered(netOrder, candidatesByNet, columns, totalCandidates);

	if (columns.empty())
		return;

	sortViaColumnsByX(columns);

	const double colMinGap = viaColumnMinCenterGapUm(spacingRep, cutBox);

	if (netOrder.size() < 2) {
		const size_t switchDeadbandVias = viaColumnSwitchDeadband(totalCandidates, columns.size());
		selectFillableColumnKeys(columns, colMinGap, switchDeadbandVias, fillableKeys);
		return;
	}

	// Multi-net: build per-net sorted column lists, then interleave by alternating nets.
	// This ensures each net gets roughly equal columns and adjacent placed columns belong
	// to different nets, so the backstop spacing check sees no same-row cross-net conflicts.
	vector<vector<ViaColumn> > perNet(netOrder.size());
	for (size_t i = 0; i < columns.size(); ++i) {
		for (size_t n = 0; n < netOrder.size(); ++n) {
			if (columns[i].net == netOrder[n]) {
				perNet[n].push_back(columns[i]);
				break;
			}
		}
	}

	// Two-pointer merge: alternate nets, always picking the first column of the current net
	// that is >= colMinGap from lastFilledX.
	vector<size_t> idx(netOrder.size(), 0);
	double lastFilledX = -1e30;
	size_t nextNet = 0;
	bool progress = true;
	while (progress) {
		progress = false;
		// Try each net in round-robin starting from nextNet
		for (size_t attempt = 0; attempt < netOrder.size(); ++attempt) {
			size_t n = (nextNet + attempt) % netOrder.size();
			// Advance past columns too close to lastFilledX
			while (idx[n] < perNet[n].size() && perNet[n][idx[n]].x - lastFilledX < colMinGap)
				++idx[n];
			if (idx[n] >= perNet[n].size())
				continue;
			fillableKeys.insert(perNet[n][idx[n]].key);
			lastFilledX = perNet[n][idx[n]].x;
			++idx[n];
			nextNet = (n + 1) % netOrder.size();
			progress = true;
			break;
		}
	}
}


////////////////////////////////////////////////
//// NetBox — one candidate cut tagged with its net (index into netOrder).
////////////////////////////////////////////////
struct NetBox {
	FilteredViaCut cut;
	size_t netIdx;
};


////////////////////////////////////////////////
//// bboxLessByY — order cuts by center-y (used to assign per-column row ordinals).
////////////////////////////////////////////////
static bool
bboxLessByY(const Bbox &a, const Bbox &b)
{
	return (a.lly + a.ury) < (b.lly + b.ury);
}


static bool
filteredViaCutLessByY(const FilteredViaCut &a, const FilteredViaCut &b)
{
	return bboxLessByY(a.box, b.box);
}


////////////////////////////////////////////////
//// netBoxLessByYThenX — row-major order: center-y then center-x.
////////////////////////////////////////////////
static bool
netBoxLessByYThenX(const NetBox &a, const NetBox &b)
{
	const double ay = (a.cut.box.lly + a.cut.box.ury) * 0.5;
	const double by = (b.cut.box.lly + b.cut.box.ury) * 0.5;
	if (ay < by - 1e-9)
		return true;
	if (ay > by + 1e-9)
		return false;

	const double ax = (a.cut.box.llx + a.cut.box.urx) * 0.5;
	const double bx = (b.cut.box.llx + b.cut.box.urx) * 0.5;
	return ax < bx;
}


////////////////////////////////////////////////
//// minPhaseIndexGap — minimum row-index separation between two net phases at a given stride.
////////////////////////////////////////////////
static size_t
minPhaseIndexGap(size_t phaseA, size_t phaseB, size_t stride)
{
	if (stride == 0)
		return 0;

	if (phaseA == phaseB)
		return 0;

	const size_t forward = (phaseB + stride - phaseA) % stride;
	const size_t backward = (phaseA + stride - phaseB) % stride;
	const size_t d = min(forward, backward);

	return (d == 0) ? stride : d;
}


////////////////////////////////////////////////
//// estimateRowPitchUm — minimum center-y step between consecutive cuts in any column.
////////////////////////////////////////////////
static double
estimateRowPitchUm(const ViaNetFilteredBuckets &candidatesByNet)
{
	double minPitch = 0.0;

	for (ViaNetFilteredBuckets::const_iterator netIt = candidatesByNet.begin(); netIt != candidatesByNet.end(); ++netIt) {
		map<long, vector<FilteredViaCut> > byColumn;

		for (size_t i = 0; i < netIt->second.size(); ++i)
			byColumn[viaColumnKey(netIt->second[i].box)].push_back(netIt->second[i]);

		for (map<long, vector<FilteredViaCut> >::iterator colIt = byColumn.begin(); colIt != byColumn.end(); ++colIt) {
			sort(colIt->second.begin(), colIt->second.end(), filteredViaCutLessByY);

			for (size_t r = 1; r < colIt->second.size(); ++r) {
				const double cy0 = (colIt->second[r - 1].box.lly + colIt->second[r - 1].box.ury) * 0.5;
				const double cy1 = (colIt->second[r].box.lly + colIt->second[r].box.ury) * 0.5;
				const double pitch = cy1 - cy0;

				if (pitch > VIA_SPACING_GAP_TOL_UM && (minPitch == 0.0 || pitch < minPitch))
					minPitch = pitch;
			}
		}
	}

	return minPitch;
}


////////////////////////////////////////////////
//// estimateColumnPitchUm — minimum center-x step between distinct candidate columns.
////////////////////////////////////////////////
static double
estimateColumnPitchUm(const ViaNetFilteredBuckets &candidatesByNet)
{
	vector<double> centers;

	for (ViaNetFilteredBuckets::const_iterator netIt = candidatesByNet.begin(); netIt != candidatesByNet.end(); ++netIt) {
		for (size_t i = 0; i < netIt->second.size(); ++i) {
			const Bbox &box = netIt->second[i].box;
			centers.push_back((box.llx + box.urx) * 0.5);
		}
	}

	if (centers.size() < 2)
		return 0.0;

	sort(centers.begin(), centers.end());

	double minPitch = 0.0;
	for (size_t i = 1; i < centers.size(); ++i) {
		const double pitch = centers[i] - centers[i - 1];

		if (pitch > VIA_SPACING_GAP_TOL_UM && (minPitch == 0.0 || pitch < minPitch))
			minPitch = pitch;
	}

	return minPitch;
}


////////////////////////////////////////////////
//// conservativeSpacingRep — max H/V/corner across all filtered candidates (stride pre-check).
////////////////////////////////////////////////
static FilteredViaCut
conservativeSpacingRep(const ViaNetFilteredBuckets &candidatesByNet)
{
	FilteredViaCut rep;
	rep.min_space_h_um = 0.0;
	rep.min_space_v_um = 0.0;
	rep.min_space_corner_um = 0.0;
	rep.min_spacing_um = 0.0;

	for (ViaNetFilteredBuckets::const_iterator netIt = candidatesByNet.begin(); netIt != candidatesByNet.end(); ++netIt) {
		for (size_t i = 0; i < netIt->second.size(); ++i) {
			const FilteredViaCut &cut = netIt->second[i];

			rep.min_space_h_um = max(rep.min_space_h_um, cut.min_space_h_um);
			rep.min_space_v_um = max(rep.min_space_v_um, cut.min_space_v_um);
			rep.min_space_corner_um = max(rep.min_space_corner_um, cut.min_space_corner_um);
			rep.min_spacing_um = max(rep.min_spacing_um, cut.min_spacing_um);
		}
	}

	return rep;
}


////////////////////////////////////////////////
//// representativeCutBoxUm — median-ish cut size from first non-empty candidate bucket.
////////////////////////////////////////////////
static Bbox
representativeCutBoxUm(const ViaNetFilteredBuckets &candidatesByNet)
{
	for (ViaNetFilteredBuckets::const_iterator netIt = candidatesByNet.begin(); netIt != candidatesByNet.end(); ++netIt) {
		if (!netIt->second.empty())
			return netIt->second.front().box;
	}

	return Bbox{0.0, 0.0, 0.0, 0.0};
}


////////////////////////////////////////////////
//// stridePassesAdjacentColumnCheck — synthetic adjacent-column pair at row phase offset.
////////////////////////////////////////////////
static bool
stridePassesAdjacentColumnCheck(size_t phaseA, size_t phaseB, size_t stride, double rowPitch, double colPitch,
                                const FilteredViaCut &spacingRep, const Bbox &cutBox)
{
	const double cutW = cutBox.urx - cutBox.llx;
	const double cutH = cutBox.ury - cutBox.lly;

	if (cutW <= 0.0 || cutH <= 0.0 || rowPitch <= 0.0 || colPitch <= 0.0)
		return true;

	const size_t rowGap = minPhaseIndexGap(phaseA, phaseB, stride);
	const double dyAlign = rowGap * rowPitch;

	FilteredViaCut cutA = spacingRep;
	cutA.box = Bbox{0.0, 0.0, cutW, cutH};

	FilteredViaCut cutB = spacingRep;
	cutB.box = Bbox{colPitch, dyAlign, colPitch + cutW, dyAlign + cutH};

	if (dyAlign < VIA_SPACING_GAP_TOL_UM) {
		const double edgeGapH = colPitch - cutW;
		double reqDx = 0.0;
		double reqDy = 0.0;
		orientedSpacingReqDxDy(spacingRep, spacingRep, cutBox, reqDx, reqDy);
		(void)reqDy;
		return gapMeetsReq(edgeGapH, reqDx);
	}

	return viaCutPairDirectionalSpacingOk(cutA, cutB);
}


////////////////////////////////////////////////
//// minRowStrideForPitch — consecutive kept rows must satisfy center-y gap >= cutH + reqV.
////////////////////////////////////////////////
static size_t
minRowStrideForPitch(double rowPitch, const Bbox &cutBox, const FilteredViaCut &spacingRep)
{
	const double cutH = cutBox.ury - cutBox.lly;
	if (rowPitch <= 0.0 || cutH <= 0.0)
		return 1;

	double reqDx = 0.0;
	double reqDy = 0.0;
	orientedSpacingReqDxDy(spacingRep, spacingRep, cutBox, reqDx, reqDy);
	(void)reqDx;

	const double minCenterGap = cutH + reqDy;
	const size_t stride = static_cast<size_t>(max(0.0, ceil(minCenterGap / rowPitch) - 1e-9));

	return (stride < 1) ? 1 : stride;
}


////////////////////////////////////////////////
//// deriveViaRowStride — Step 5: smallest stride where staggered adjacent-column pairs pass directional spacing.
////////////////////////////////////////////////
static size_t
deriveViaRowStride(const vector<string> &netOrder, const ViaNetFilteredBuckets &candidatesByNet, ostream &log)
{
	const size_t MAX_STRIDE = 8;
	const size_t numNets = netOrder.size();

	const double rowPitch = estimateRowPitchUm(candidatesByNet);
	const double colPitch = estimateColumnPitchUm(candidatesByNet);
	const FilteredViaCut spacingRep = conservativeSpacingRep(candidatesByNet);
	const Bbox cutBox = representativeCutBoxUm(candidatesByNet);

	const size_t minStrideFromPitch = minRowStrideForPitch(rowPitch, cutBox, spacingRep);

	if (numNets < 2 || rowPitch <= 0.0 || colPitch <= 0.0) {
		log << "-I- deriveViaRowStride: stride=" << minStrideFromPitch
		    << " (single-net or pitch unknown; rowPitch="
		    << fixed << setprecision(4) << rowPitch << " colPitch=" << colPitch
		    << " minFromPitch=" << minStrideFromPitch << ")\n\n";
		return minStrideFromPitch;
	}

	for (size_t stride = minStrideFromPitch; stride <= MAX_STRIDE; ++stride) {
		bool ok = true;

		for (size_t na = 0; na < numNets && ok; ++na) {
			for (size_t nb = na + 1; nb < numNets && ok; ++nb) {
				const size_t phaseA = na % stride;
				const size_t phaseB = nb % stride;

				if (!stridePassesAdjacentColumnCheck(phaseA, phaseB, stride, rowPitch, colPitch, spacingRep, cutBox))
					ok = false;
			}
		}

		if (ok) {
			log << "-I- deriveViaRowStride: stride=" << stride << " rowPitchUm=" << fixed << setprecision(4)
			    << rowPitch << " colPitchUm=" << colPitch << " (directional H/V/corner pre-check)\n\n";
			return stride;
		}
	}

	log << "-W- deriveViaRowStride: no stride <= " << MAX_STRIDE
	    << " passed adjacent-column check; using stride=" << minStrideFromPitch
	    << " rowPitchUm=" << fixed << setprecision(4) << rowPitch << " colPitchUm=" << colPitch << "\n\n";
	return minStrideFromPitch;
}


////////////////////////////////////////////////
//// waterFillSparseFilterByNet — staggered via-density fill. Candidate cuts conflict horizontally,
//// vertically AND diagonally (all king-move neighbors < minSpace), so a full or every-other-row fill
//// in one column blocks the adjacent different-net column entirely (whole-column gaps). Within each
//// net's column (cuts sorted by y) keep every stride-th row, phased per net
//// (net i keeps rows where ordinal % stride == i % stride). Stride is derived from grid pitch
//// and directional H/V/corner spacing (Step 5), not hardcoded.
//// filteredViaCutSpacingOk is the legality backstop. keptOut is flat; placedByNet per-net counts.
////////////////////////////////////////////////
static void
waterFillSparseFilterByNet(const vector<string> &netOrder, const ViaNetFilteredBuckets &candidatesByNet, const vector<Bbox> &fixedViaObstacles, vector<FilteredViaCut> &keptOut, map<string, size_t> &placedByNet, ostream &log)
{
	const FilteredViaCut spacingRep = conservativeSpacingRep(candidatesByNet);
	const Bbox cutBox = representativeCutBoxUm(candidatesByNet);

	set<long> fillableColumnKeys;
	selectFillableViaColumnsFiltered(netOrder, candidatesByNet, spacingRep, cutBox, fillableColumnKeys);

	const size_t viaRowStride = deriveViaRowStride(netOrder, candidatesByNet, log);

	keptOut.clear();
	placedByNet.clear();

	for (size_t i = 0; i < netOrder.size(); ++i)
		placedByNet[netOrder[i]] = 0;

	size_t totalCandidates = 0;
	double minSpacingSeen = -1.0;
	double maxSpacingSeen = -1.0;
	for (size_t n = 0; n < netOrder.size(); ++n) {
		const vector<FilteredViaCut> &cands = candidatesByNet.at(netOrder[n]);
		totalCandidates += cands.size();
		for (size_t i = 0; i < cands.size(); ++i) {
			minSpacingSeen = (minSpacingSeen < 0.0) ? cands[i].min_spacing_um : min(minSpacingSeen, cands[i].min_spacing_um);
			maxSpacingSeen = max(maxSpacingSeen, cands[i].min_spacing_um);
		}
	}

	// Staggered pattern pre-select: per net, group cuts by column (center-x), sort each column by y,
	// keep every viaRowStride-th candidate row at the net's phase, and enforce physical center-y gap.
	double reqDxCol = 0.0;
	double reqDyCol = 0.0;
	orientedSpacingReqDxDy(spacingRep, spacingRep, cutBox, reqDxCol, reqDyCol);
	const double minRowCenterGapUm = (cutBox.ury - cutBox.lly) + reqDyCol;

	vector<NetBox> patternKept;
	for (size_t n = 0; n < netOrder.size(); ++n) {
		const vector<FilteredViaCut> &cands = candidatesByNet.at(netOrder[n]);

		map<long, vector<FilteredViaCut> > byColumn;
		for (size_t i = 0; i < cands.size(); ++i)
			byColumn[viaColumnKey(cands[i].box)].push_back(cands[i]);

		const size_t phase = n % viaRowStride;
		for (map<long, vector<FilteredViaCut> >::iterator it = byColumn.begin(); it != byColumn.end(); ++it) {
			if (!fillableColumnKeys.empty() && fillableColumnKeys.find(it->first) == fillableColumnKeys.end())
				continue;

			sort(it->second.begin(), it->second.end(), filteredViaCutLessByY);
			double lastKeptCy = -1e30;
			for (size_t r = 0; r < it->second.size(); ++r) {
				if (r % viaRowStride != phase)
					continue;

				const double cy = (it->second[r].box.lly + it->second[r].box.ury) * 0.5;
				if (cy - lastKeptCy + VIA_SPACING_GAP_TOL_UM < minRowCenterGapUm)
					continue;

				lastKeptCy = cy;
				NetBox nb;
				nb.cut = it->second[r];
				nb.netIdx = n;
				patternKept.push_back(nb);
			}
		}
	}

	sort(patternKept.begin(), patternKept.end(), netBoxLessByYThenX);

	// Legality backstop: keep a pattern cut only if it clears directional H/V/corner spacing.
	for (size_t i = 0; i < patternKept.size(); ++i) {
		if (filteredViaCutSpacingOk(patternKept[i].cut, keptOut, fixedViaObstacles)) {
			keptOut.push_back(patternKept[i].cut);
			placedByNet[netOrder[patternKept[i].netIdx]]++;
		}
	}

	log << "-I- waterFillSparseFilterByNet: kept=" << keptOut.size()
	    << " of " << totalCandidates << " stride=" << viaRowStride
	    << " spacingUm=" << fixed << setprecision(4)
	    << minSpacingSeen << ".." << maxSpacingSeen << " (max H/V/corner summary)\n";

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

		oaCoord llx_dbu = umToDbu(viaCut.llx, dbuPerUU);
		oaCoord lly_dbu = umToDbu(viaCut.lly, dbuPerUU);
		oaCoord urx_dbu = umToDbu(viaCut.urx, dbuPerUU);
		oaCoord ury_dbu = umToDbu(viaCut.ury, dbuPerUU);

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
fillViasNetsContainerMain(const string &cellName, const string &libName, const string &nets, const string &select_cds_vias, const string &vias_container_cell, const CutClassSpacingByVia &cutClassSpacingByVia, const vector<AvailableViaIntersectionGroup> &viaIntersectionGroups, const vector<ExistingViaGroup> &existingViaGroups, ostream &log)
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
		// ICV available-intersection positions for bv0 are pre-validated placements;
		// loading existing_bv0 as obstacles blocks all candidates due to tight column pitch.
		if (viaName != "bv0")
			collectExistingBoxesForVia(viaName, existingViaGroups, fixedViaObstacles);
		{
			vector<Bbox> layoutObstacles;
			collectExistingViaRectsFromTopCell(libName, cellName, layerNum, purposeNum, dbuPerUU, layoutObstacles, log);
			fixedViaObstacles.insert(fixedViaObstacles.end(), layoutObstacles.begin(), layoutObstacles.end());
		}

		vector<FilteredViaCut> keptFiltered;
		map<string, size_t> placedByNet;
		waterFillSparseFilterByNet(netOrder, filteredByNet, fixedViaObstacles, keptFiltered, placedByNet, log);

		vector<Bbox> keptCandidates;
		keptCandidates.reserve(keptFiltered.size());
		for (size_t ki = 0; ki < keptFiltered.size(); ++ki)
			keptCandidates.push_back(keptFiltered[ki].box);

		placeKeptViaCuts(viaContainer, layerNum, purposeNum, dbuPerUU, viaName, keptCandidates, log);
	}

	log << "opened via container " << libName << "/" << vias_container_cell << "\n\n";
	try {
		generated_cvId->save();
	} catch (...) {
		generated_cvId->close();
		throw;
	}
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
parseArgs(int argc, char *argv[], string &run_area, string &cell, string &dst_lib, string &nets, string &select_cds_vias, string &vias_container_cell, string &icv_layout_errors, string &vias_sizes_info, bool &verbose)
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
		{"verbose",               no_argument,       0, 'v'},
		{0, 0, 0, 0}
	};

	int c;
	int option_index = 0;

	while ((c = getopt_long(argc, argv, "hA:C:L:N:S:B:E:G:v", long_options, &option_index)) != -1) {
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
	if (sscanf(line.c_str() + 4, "%255[^#]#%63[^#]#%63[^#]#%63[^#]", n, v, lo, up) != 4)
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
loadInfoAndFillContainer(const string &cell, const string &dst_lib, const string &nets, const string &select_cds_vias, const string &vias_container_cell, const string &icv_layout_errors, const string &vias_sizes_info, bool verbose, ostream &log)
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

	if (fillViasNetsContainerMain(cell, dst_lib, nets, select_cds_vias, vias_container_cell, cutClassSpacingByVia, viaIntersectionGroups, existingViaGroups, log) != 0)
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

	if (argc <= 1) {
		Usage(argv[0]);
		return 1;
	}

	if (parseArgs(argc, argv, run_area, cell, dst_lib, nets, select_cds_vias, vias_container_cell, icv_layout_errors, vias_sizes_info, verbose) == PARSE_ARGS_HELP) {
		return 0;
	}

	if (run_area.empty() || cell.empty() || dst_lib.empty()
	    || nets.empty() || select_cds_vias.empty() || vias_container_cell.empty() || icv_layout_errors.empty() || vias_sizes_info.empty()) {
		cerr << "-E- all of --run_area --cell --dst_lib --nets --select_cds_vias --vias_container_cell --icv_layout_errors --vias_sizes_info are required" << endl;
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

	logWorkflowArgs(run_area, cell, dst_lib, nets, select_cds_vias, vias_container_cell, icv_layout_errors, vias_sizes_info, log);

	initOaAndLibs(wsArea, log);

	if (loadInfoAndFillContainer(cell, dst_lib, nets, select_cds_vias, vias_container_cell, icv_layout_errors, vias_sizes_info, verbose, log) != 0)
		return 1;

	cout << "see logfile " << logFile << endl << endl;
	cout << "Finished..." << endl;

	return 0;
}
