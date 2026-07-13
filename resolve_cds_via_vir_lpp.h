#ifndef RESOLVE_CDS_VIA_VIR_LPP_H
#define RESOLVE_CDS_VIA_VIR_LPP_H

#include <oaDesignDB.h>
#include <iosfwd>
#include <string>

bool resolveCdsViaVirLpp(oaDesign *design, const std::string &viaVir, oaLayerNum &layerNum, oaPurposeNum &purposeNum, std::ostream &log);

#endif
