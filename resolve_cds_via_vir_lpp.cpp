/*
 * Shared CDS layer/purpose resolution for via rectangles (oaLayer::find by viaVir;
 * oaPurpose::find "drawing"). Used by parse_via_ratio_rdb and via_engine_cpp_add_vias.
 */

#include "resolve_cds_via_vir_lpp.h"

#include <iostream>
#include <string>

using namespace std;
using namespace oa;

bool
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
