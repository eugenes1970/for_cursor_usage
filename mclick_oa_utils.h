/*
 * mclick_oa_utils.h — Shared OA utilities for MCLICK C++ placement tools
 *
 * Includes: cds.lib parsing, library/design opening, master resolution,
 * pin bbox collection, M1 shape flattening, cost computation functions.
 *
 * Used by both mclick_net_cost.cpp (standalone cost tool) and
 * mclick_sa_engine.cpp (SA placement engine).
 */
#ifndef MCLICK_OA_UTILS_H
#define MCLICK_OA_UTILS_H

#include <algorithm>
#include <iostream>
#include <fstream>
#include <string>
#include <map>
#include <vector>
#include <sstream>
#include <unordered_set>
#include <unordered_map>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstdint>
#include <cctype>
#include <cstring>
#include <iomanip>
#include <chrono>
#include "oaDesignDB.h"

using namespace OpenAccess_4;

// ============================================================================
// Pin bbox in top coords + instance row Y
// ============================================================================
struct PinBbox {
  oaCoord llx = 0, lly = 0, urx = 0, ury = 0;
  double  instRowY = 0;
};

// ============================================================================
// Power net exclusion
// ============================================================================
static const std::unordered_set<std::string> kPowerNetNames = {
  "GND", "VSS", "VDD", "VSSA", "VDDA", "VDDA_DM", "VSSA_DM", "VDDA_reg",
  "VDDA12", "VDDA18", "VDDP", "AVSS", "DVDD", "dvdd", "dgnd", "AGND"
};

static inline bool isPowerNet(const std::string& netName) {
  if (netName.empty()) return false;
  return kPowerNetNames.find(netName) != kPowerNetNames.end();
}

// ============================================================================
// Row key
// ============================================================================
static constexpr int64_t ROW_Y_TOLERANCE_DBU = 1;

static inline int64_t rowKeyFromInstRowY(double instRowY) {
  return static_cast<int64_t>(std::round(instRowY / static_cast<double>(ROW_Y_TOLERANCE_DBU))) * ROW_Y_TOLERANCE_DBU;
}

// ============================================================================
// cds.lib parsing
// ============================================================================
static inline std::string oaUtilTrim(const std::string& s) {
  size_t start = s.find_first_not_of(" \t");
  if (start == std::string::npos) return "";
  size_t end = s.find_last_not_of(" \t");
  return s.substr(start, end == std::string::npos ? std::string::npos : end - start + 1);
}

static inline std::vector<std::string> oaUtilTokenize(const std::string& s) {
  std::vector<std::string> out;
  std::istringstream iss(s);
  std::string t;
  while (iss >> t) out.push_back(t);
  return out;
}

static inline std::string expandEnvVars(std::string path) {
  std::string out;
  out.reserve(path.size());
  for (size_t i = 0; i < path.size(); ) {
    if (path[i] == '$' && i + 1 < path.size()) {
      size_t start = i + 1, end = start;
      if (path[start] == '{') {
        start++; end = path.find('}', start);
        if (end == std::string::npos) { out += path[i]; i++; continue; }
        const char* v = getenv(path.substr(start, end - start).c_str());
        if (v) out += v; i = end + 1; continue;
      }
      while (end < path.size() && (std::isalnum(static_cast<unsigned char>(path[end])) || path[end] == '_')) end++;
      if (end > start) { const char* v = getenv(path.substr(start, end - start).c_str()); if (v) out += v; i = end; continue; }
    }
    out += path[i]; i++;
  }
  return out;
}

static inline std::string resolvePath(const std::string& cdsLibDir, const std::string& path) {
  std::string p = expandEnvVars(path);
  if (p.empty() || p[0] == '/') return p;
  std::string base = cdsLibDir;
  if (!base.empty() && base.back() != '/') base += '/';
  return base + p;
}

static inline std::map<std::string, std::string> getLibraryPathsRecursive(
    const std::string& cdsLibPath, std::unordered_set<std::string>& alreadyIncluded) {
  std::map<std::string, std::string> libPathMap;
  std::ifstream f(cdsLibPath);
  if (!f) return libPathMap;
  size_t lastSlash = cdsLibPath.find_last_of("/\\");
  std::string parentDir = (lastSlash != std::string::npos) ? cdsLibPath.substr(0, lastSlash) : ".";
  std::string line;
  while (std::getline(f, line)) {
    line = oaUtilTrim(line);
    if (line.empty() || line[0] == '#') continue;
    auto tokens = oaUtilTokenize(line);
    if ((tokens[0] == "INCLUDE" || tokens[0] == "SOFTINCLUDE") && tokens.size() >= 2) {
      std::string inc = resolvePath(parentDir, tokens[1]);
      if (alreadyIncluded.count(inc)) continue;
      alreadyIncluded.insert(inc);
      auto sub = getLibraryPathsRecursive(inc, alreadyIncluded);
      for (auto& kv : sub) libPathMap.insert(kv);
    } else if ((tokens[0] == "DEFINE" || tokens[0] == "SOFTDEFINE") && tokens.size() >= 3) {
      libPathMap[tokens[1]] = resolvePath(parentDir, tokens[2]);
    } else if (tokens[0] == "UNDEFINE" && tokens.size() >= 2) {
      libPathMap.erase(tokens[1]);
    }
  }
  return libPathMap;
}

static inline std::map<std::string, std::string> getLibraryPaths(const std::string& cdsLibPath) {
  std::unordered_set<std::string> alreadyIncluded;
  alreadyIncluded.insert(cdsLibPath);
  return getLibraryPathsRecursive(cdsLibPath, alreadyIncluded);
}

static inline void openLibraries(const std::string& cdsLibPath, std::vector<oaLib*>& libs) {
  auto paths = getLibraryPaths(cdsLibPath);
  oaNativeNS oaNS;
  for (auto& it : paths) {
    try {
      oaDesignInit();
      oaLib* lib = oaLib::open(oaScalarName(oaNS, it.first.c_str()), oaString(it.second.c_str()));
      lib->getAccess(oacReadLibAccess, 600);
      libs.push_back(lib);
    } catch (oaCompatibilityError& ex) { std::cerr << "Compatibility error: " << ex.getMsg() << "\n"; throw;
    } catch (oaException& ex) { std::cerr << "Warning: skip lib " << it.first << " (" << ex.getMsg() << ")\n"; }
  }
}

// ============================================================================
// Design opening
// ============================================================================
static inline oaDesign* openDesign(const std::string& libName, const std::string& cellName,
    const std::string& viewName, bool silentIfMissing = false) {
  oaNativeNS oaNS;
  oaScalarName oaLibName(oaNS, libName.c_str());
  oaScalarName oaCellName(oaNS, cellName.c_str());
  oaScalarName oaViewName(oaNS, viewName.c_str());
  if (!oaDesign::exists(oaLibName, oaCellName, oaViewName)) {
    if (!silentIfMissing) std::cerr << "Design does not exist: " << libName << " " << cellName << " " << viewName << "\n";
    return nullptr;
  }
  return oaDesign::open(oaLibName, oaCellName, oaViewName, 'r');
}

static inline oaDesign* openDesignSilent(const std::string& lib, const std::string& cell, const std::string& view) {
  return openDesign(lib, cell, view, true);
}

// ============================================================================
// Master design cache
// ============================================================================
using MasterDesignCache = std::unordered_map<std::string, oaDesign*>;

static inline oaDesign* getMasterDesign(MasterDesignCache& cache, oaInst* inst,
    oaDesign* (*openDesignFn)(const std::string&, const std::string&, const std::string&),
    std::unordered_set<std::string>* missingMasters) {
  oaDesign* master = inst->getMaster();
  if (master) return master;
  oaNativeNS oaNS;
  oaString libStr, cellStr, viewStr;
  inst->getLibName(oaNS, libStr); inst->getCellName(oaNS, cellStr); inst->getViewName(oaNS, viewStr);
  std::string l(libStr), c(cellStr), v(viewStr);
  std::string key; key.reserve(l.size()+c.size()+v.size()+2);
  key.assign(l).append(1,'/').append(c).append(1,'/').append(v);
  auto it = cache.find(key);
  if (it != cache.end()) return it->second;
  master = openDesignFn(l, c, v);
  if (master) { cache[std::move(key)] = master; }
  else { if (missingMasters) missingMasters->insert(key); }
  return master;
}

// ============================================================================
// Layer / purpose lookup
// ============================================================================
static inline oaLayerNum getLayerNumByName(oaTech* tech, const char* layerName) {
  if (!tech || !layerName) return 0;
  oaIter<oaLayer> it(tech->getLayers());
  std::string want(layerName);
  while (oaLayer* lay = it.getNext()) { oaString name; lay->getName(name); if (std::string(name) == want) return lay->getNumber(); }
  return 0;
}

static inline std::string getLayerNameByNum(oaTech* tech, oaLayerNum num) {
  if (!tech || num == 0) return "";
  oaIter<oaLayer> it(tech->getLayers());
  while (oaLayer* lay = it.getNext()) { if (lay->getNumber() == num) { oaString name; lay->getName(name); return std::string(name); } }
  return "";
}

static inline oaLayerNum getM1LayerNum(oaTech* tech) {
  static std::unordered_map<oaTech*, oaLayerNum> cache;
  auto it = cache.find(tech);
  if (it != cache.end()) return it->second;
  oaLayerNum n = getLayerNumByName(tech, "m1");
  if (!n) n = getLayerNumByName(tech, "metal1");
  if (!n) n = getLayerNumByName(tech, "m0");
  if (!n) n = getLayerNumByName(tech, "metal0");
  cache[tech] = n;
  return n;
}

static inline oaPurposeNum getPurposeNum(oaTech* tech, const char* purposeName) {
  if (!tech || !purposeName) return 0;
  if (std::strcmp(purposeName, "pin") == 0) {
    static std::unordered_map<oaTech*, oaPurposeNum> pinCache;
    auto it = pinCache.find(tech);
    if (it != pinCache.end()) return it->second;
    oaIter<oaPurpose> it2(tech->getPurposes());
    oaPurposeNum num = 0;
    while (oaPurpose* purp = it2.getNext()) { oaString pname; purp->getName(pname); if (std::string(pname) == "pin") { num = purp->getNumber(); break; } }
    pinCache[tech] = num;
    return num;
  }
  oaIter<oaPurpose> it(tech->getPurposes());
  while (oaPurpose* purp = it.getNext()) { oaString pname; purp->getName(pname); if (std::string(pname) == purposeName) return purp->getNumber(); }
  return 0;
}

// ============================================================================
// Instance bbox shape — ("instance" "drawing") or master bBox fallback
//   Matches SKILL instanceBBoxShape(inst): the tight placement outline
//   (excludes well extensions that go beyond the cell boundary)
// ============================================================================
using InstanceBBoxCache = std::unordered_map<std::string, std::array<oaCoord,4>>;

// Resolve "instance" layer number using oaLayer::find() which searches
// the tech AND all its referenced/inherited techs.
static inline oaLayerNum resolveInstanceLayerNum(oaTech* topTech) {
  if (!topTech) return 0;
  const char* names[] = {"instance", "Instance", "prBoundary", "boundary",
                         "BOUNDARY", "cellBBox"};
  for (const char* nm : names) {
    oaLayer* lay = oaLayer::find(topTech, oaString(nm));
    if (lay) {
      oaLayerNum n = lay->getNumber();
      std::cerr << "  (found \"" << nm << "\" layer=" << n << ")\n";
      return n;
    }
  }
  return 0;
}

// Get the tight instance bbox shape from a master block.
// Strategy:
//   1. If instLayerNum > 0, match shapes by that layer number.
//   2. Otherwise, find a shape whose LL is (0,0) and bbox is strictly
//      inside the master bBox — this is the cell boundary shape.
//   3. Fallback: master->getBBox().
static inline std::array<oaCoord,4> getInstanceBBoxShape(
    oaBlock* masterBlock, oaLayerNum instLayerNum, bool diagLog = false) {
  oaBox fallback; masterBlock->getBBox(fallback);
  std::array<oaCoord,4> fb = {{fallback.left(), fallback.bottom(),
                                fallback.right(), fallback.top()}};

  // Strategy 1: match by known layer number
  if (instLayerNum > 0) {
    oaIter<oaShape> it(masterBlock->getShapes());
    while (oaShape* shape = it.getNext()) {
      if (shape->getLayerNum() == instLayerNum) {
        oaBox b; shape->getBBox(b);
        if (diagLog) std::cerr << "  IBBS: matched layer " << instLayerNum
          << " bbox=(" << b.left() << "," << b.bottom()
          << "," << b.right() << "," << b.top() << ")\n";
        return {{b.left(), b.bottom(), b.right(), b.top()}};
      }
    }
  }

  // Strategy 2: find shape with LL=(0,0) strictly inside master bBox
  oaIter<oaShape> it2(masterBlock->getShapes());
  while (oaShape* shape = it2.getNext()) {
    oaBox b; shape->getBBox(b);
    if (b.left() == 0 && b.bottom() == 0 &&
        b.right() > 0 && b.top() > 0 &&
        b.right() <= fallback.right() && b.top() <= fallback.top() &&
        (b.right() < fallback.right() || b.top() < fallback.top() ||
         fallback.left() < 0 || fallback.bottom() < 0)) {
      if (diagLog) std::cerr << "  IBBS: found (0,0)-origin shape layer="
        << shape->getLayerNum() << " bbox=(" << b.left() << "," << b.bottom()
        << "," << b.right() << "," << b.top() << ")\n";
      return {{b.left(), b.bottom(), b.right(), b.top()}};
    }
  }

  if (diagLog) std::cerr << "  IBBS: using master bBox fallback=("
    << fb[0] << "," << fb[1] << "," << fb[2] << "," << fb[3] << ")\n";
  return fb;
}

static inline std::array<oaCoord,4> getInstanceBBoxShapeCached(
    oaBlock* masterBlock, oaLayerNum instLayerNum, const std::string& masterKey,
    InstanceBBoxCache& cache) {
  auto it = cache.find(masterKey);
  if (it != cache.end()) return it->second;
  auto bb = getInstanceBBoxShape(masterBlock, instLayerNum, false);
  cache[masterKey] = bb;
  return bb;
}

// ============================================================================
// Pin figure type checks
// ============================================================================
static inline bool isPinFigShape(oaPinFig* fig) {
  oaTypeEnum t = static_cast<oaTypeEnum>(fig->getType());
  return t == oacRectType || t == oacPolygonType || t == oacPathType ||
         t == oacPathSegType || t == oacLineType || t == oacArcType ||
         t == oacDonutType || t == oacDotType || t == oacEllipseType || t == oacTextType;
}

static inline bool isPinFigVia(oaPinFig* fig) {
  oaTypeEnum t = static_cast<oaTypeEnum>(fig->getType());
  return t == oacStdViaType || t == oacCustomViaType;
}

// ============================================================================
// Pin metal layer names
// ============================================================================
static const std::unordered_set<std::string> kPinMetalLayerNames = {
  "m0", "metal0", "M0", "Metal0",
  "m1", "metal1", "M1", "Metal1",
  "m2", "metal2", "M2", "Metal2"
};

// ============================================================================
// Collect pin bboxes for one net in top-level coordinates
// ============================================================================
static inline std::vector<PinBbox> collectPinBboxes(oaNet* net, oaBlock* block, oaDesign* design,
    MasterDesignCache& masterCache,
    oaDesign* (*openDesignFn)(const std::string&, const std::string&, const std::string&),
    std::unordered_set<std::string>* missingMasters) {
  (void)design; (void)block;
  std::vector<PinBbox> out;
  oaIter<oaInstTerm> it(net->getInstTerms());
  while (oaInstTerm* instTerm = it.getNext()) {
    oaInst* inst = instTerm->getInst();
    oaDesign* master = getMasterDesign(masterCache, inst, openDesignFn, missingMasters);
    if (!master || !master->getTopBlock() || !master->getTopBlock()->isValid()) continue;
    oaTerm* term = instTerm->getTerm();
    if (!term || !term->isValid()) continue;
    oaPoint origin; inst->getOrigin(origin);
    oaTransform instXform(origin, inst->getOrient());
    oaBox masterBox; master->getTopBlock()->getBBox(masterBox);
    oaBox instBox; masterBox.transform(instXform, instBox);
    double instRowY = static_cast<double>(instBox.bottom());
    oaTech* masterTech = master->getTech();
    if (!masterTech) continue;
    oaIter<oaPin> pinIter(term->getPins());
    while (oaPin* pin = pinIter.getNext()) {
      oaIter<oaPinFig> figIter(pin->getFigs());
      while (oaPinFig* fig = figIter.getNext()) {
        if (!isPinFigShape(fig)) continue;
        oaLayerNum figLayerNum = static_cast<oaShape*>(fig)->getLayerNum();
        if (figLayerNum == 0) continue;
        std::string layerName = getLayerNameByNum(masterTech, figLayerNum);
        if (kPinMetalLayerNames.find(layerName) == kPinMetalLayerNames.end()) continue;
        oaBox figBox; fig->getBBox(figBox);
        oaBox topBox; figBox.transform(instXform, topBox);
        PinBbox pb;
        pb.llx = topBox.left(); pb.lly = topBox.bottom();
        pb.urx = topBox.right(); pb.ury = topBox.top();
        pb.instRowY = instRowY;
        out.push_back(pb);
      }
    }
  }
  return out;
}

// ============================================================================
// Net bbox from pins
// ============================================================================
static inline void netBboxFromPins(const std::vector<PinBbox>& pins, oaCoord& llx, oaCoord& lly, oaCoord& urx, oaCoord& ury) {
  if (pins.empty()) { llx = lly = urx = ury = 0; return; }
  llx = pins[0].llx; lly = pins[0].lly; urx = pins[0].urx; ury = pins[0].ury;
  for (size_t i = 1; i < pins.size(); i++) {
    llx = std::min(llx, pins[i].llx); lly = std::min(lly, pins[i].lly);
    urx = std::max(urx, pins[i].urx); ury = std::max(ury, pins[i].ury);
  }
}

// ============================================================================
// Simple HPWL
// ============================================================================
static inline double calcSimpleHPWL(const std::vector<PinBbox>& pins) {
  if (pins.empty() || pins.size() == 1) return 0.0;
  oaCoord llx, lly, urx, ury;
  netBboxFromPins(pins, llx, lly, urx, ury);
  oaCoord xWidth = urx - llx, yHeight = ury - lly;
  std::unordered_set<int64_t> uniqueRowY;
  for (const auto& p : pins) uniqueRowY.insert(rowKeyFromInstRowY(p.instRowY));
  if (uniqueRowY.size() == 1) return static_cast<double>(xWidth);
  return static_cast<double>(xWidth) * static_cast<double>(uniqueRowY.size()) + static_cast<double>(yHeight);
}

// ============================================================================
// M1-aware params
// ============================================================================
struct M1AwareParams {
  oaCoord drc_minLength = 0;
  oaCoord drc_minArea = 0;
  oaCoord drc_minLength_m2 = 0;
  oaCoord drc_minArea_m2 = 0;
  double v1ViaCost = 0.053;
};

// ============================================================================
// Group pins by X coordinate
// ============================================================================
static inline std::vector<std::vector<PinBbox>> groupPinsByXCoord(const std::vector<PinBbox>& pins, oaUInt4 dbuPerUU) {
  if (pins.empty()) return {};
  std::map<int64_t, std::vector<PinBbox>> xMap;
  for (const auto& p : pins) {
    double centerX_um = (dbuPerUU > 0) ? (static_cast<double>(p.llx + p.urx) * 0.5 / static_cast<double>(dbuPerUU)) : 0.0;
    xMap[static_cast<int64_t>(std::round(centerX_um * 1000.0))].push_back(p);
  }
  std::vector<std::vector<PinBbox>> groups; groups.reserve(xMap.size());
  for (auto& kv : xMap) groups.push_back(std::move(kv.second));
  return groups;
}

// ============================================================================
// M1 gaps
// ============================================================================
static inline double calcM1GapsForSubGroups(const std::vector<std::vector<PinBbox>>& subGroups) {
  double total = 0;
  for (const auto& group : subGroups)
    for (size_t i = 1; i < group.size(); i++)
      total += static_cast<double>(group[i].lly - group[i - 1].ury);
  return total;
}

// ============================================================================
// M2 levels
// ============================================================================
static inline oaUInt4 countM2Levels(const std::vector<std::vector<PinBbox>>& subGroups, oaUInt4 dbuPerUU) {
  (void)dbuPerUU;
  std::map<int64_t, std::vector<size_t>> rowToGroups;
  for (size_t g = 0; g < subGroups.size(); g++)
    for (const auto& p : subGroups[g])
      rowToGroups[rowKeyFromInstRowY(p.instRowY)].push_back(g);
  std::vector<int64_t> rows;
  for (const auto& kv : rowToGroups) rows.push_back(kv.first);
  std::sort(rows.begin(), rows.end());
  std::unordered_set<size_t> seen;
  oaUInt4 m2Levels = 0;
  for (int64_t rowY : rows) {
    bool hasNew = false;
    for (size_t g : rowToGroups[rowY]) if (seen.find(g) == seen.end()) { hasNew = true; seen.insert(g); }
    if (hasNew) m2Levels++;
  }
  return m2Levels;
}

// ============================================================================
// Inline box transform
// ============================================================================
static inline void transformBoxInline(oaCoord L, oaCoord B, oaCoord R, oaCoord T,
    oaCoord ox, oaCoord oy, oaOrientEnum orient,
    oaCoord& nL, oaCoord& nB, oaCoord& nR, oaCoord& nT) {
  switch (orient) {
    case oacR0:    nL=L+ox;  nB=B+oy;  nR=R+ox;  nT=T+oy;  break;
    case oacR90:   nL=ox-T;  nB=L+oy;  nR=ox-B;  nT=R+oy;  break;
    case oacR180:  nL=ox-R;  nB=oy-T;  nR=ox-L;  nT=oy-B;  break;
    case oacR270:  nL=B+ox;  nB=oy-R;  nR=T+ox;  nT=oy-L;  break;
    case oacMY:    nL=ox-R;  nB=B+oy;  nR=ox-L;  nT=T+oy;  break;
    case oacMYR90: nL=ox-T;  nB=oy-R;  nR=ox-B;  nT=oy-L;  break;
    case oacMX:    nL=L+ox;  nB=oy-T;  nR=R+ox;  nT=oy-B;  break;
    case oacMXR90: nL=B+ox;  nB=L+oy;  nR=T+ox;  nT=R+oy;  break;
    default:       nL=L+ox;  nB=B+oy;  nR=R+ox;  nT=T+oy;  break;
  }
}

// ============================================================================
// BlockM1Data and cache
// ============================================================================
struct BlockM1Data {
  std::vector<std::array<oaCoord, 4>> m1ShapeBoxes;
  std::vector<std::pair<std::array<oaCoord, 4>, oaPurposeNum>> m1PinFigBoxes;
};
using BlockM1Cache = std::unordered_map<oaBlock*, BlockM1Data>;

// Collect M1 shapes/pins from a single block (non-recursive, local shapes only)
static inline void collectBlockLocalM1(BlockM1Data& out, oaBlock* block, oaLayerNum m1LayerNum, oaPurposeNum m1PinPurposeNum) {
  oaIter<oaShape> shapeIter(block->getShapes());
  while (oaShape* shape = shapeIter.getNext()) {
    if (shape->getLayerNum() != m1LayerNum) continue;
    oaBox b; shape->getBBox(b);
    out.m1ShapeBoxes.push_back({{b.left(), b.bottom(), b.right(), b.top()}});
  }
  oaIter<oaTerm> termIter(block->getTerms());
  while (oaTerm* term = termIter.getNext()) {
    if (!term || !term->isValid()) continue;
    oaIter<oaPin> pinIter(term->getPins());
    while (oaPin* pin = pinIter.getNext()) {
      oaIter<oaPinFig> figIter(pin->getFigs());
      while (oaPinFig* fig = figIter.getNext()) {
        oaBox figBox; fig->getBBox(figBox);
        oaLayerNum figLayer = 0; oaPurposeNum figPurpose = 0;
        if (isPinFigShape(fig)) { auto* s = static_cast<oaShape*>(fig); figLayer = s->getLayerNum(); figPurpose = s->getPurposeNum(); }
        else if (isPinFigVia(fig)) { auto* via = static_cast<oaVia*>(fig); auto* vd = via->getViaDef();
          if (vd) { if (vd->getLayer1Num() == m1LayerNum || vd->getLayer2Num() == m1LayerNum) figLayer = m1LayerNum; }
          figPurpose = via->getPurposeNum(); }
        if (figLayer == m1LayerNum && (m1PinPurposeNum == 0 || figPurpose == m1PinPurposeNum))
          out.m1PinFigBoxes.push_back({{figBox.left(), figBox.bottom(), figBox.right(), figBox.top()}, figPurpose});
      }
    }
  }
}

// Recursively collect all M1 shapes from a block and its sub-instances (all hierarchy levels)
// Transforms sub-instance shapes to the block's local coordinate system
static inline void buildBlockM1DataRecursive(BlockM1Data& out, oaBlock* block, oaLayerNum m1LayerNum, oaPurposeNum m1PinPurposeNum,
    MasterDesignCache& masterCache, oaDesign* (*openDesignFn)(const std::string&, const std::string&, const std::string&)) {
  out.m1ShapeBoxes.clear(); out.m1PinFigBoxes.clear();
  collectBlockLocalM1(out, block, m1LayerNum, m1PinPurposeNum);

  // Recurse into sub-instances
  oaIter<oaInst> instIter(block->getInsts());
  while (oaInst* inst = instIter.getNext()) {
    oaDesign* master = getMasterDesign(masterCache, inst, openDesignFn, nullptr);
    if (!master || !master->getTopBlock() || !master->getTopBlock()->isValid()) continue;
    oaBlock* childBlock = master->getTopBlock();

    // Recursively get all M1 data from child (includes child's sub-instances)
    BlockM1Data childData;
    buildBlockM1DataRecursive(childData, childBlock, m1LayerNum, m1PinPurposeNum, masterCache, openDesignFn);

    // Transform child shapes to parent coordinates
    oaPoint origin; inst->getOrigin(origin);
    oaCoord ox = origin.x(), oy = origin.y();
    oaOrientEnum orient = static_cast<oaOrientEnum>(static_cast<oaOrient>(inst->getOrient()));
    oaCoord nL, nB, nR, nT;
    for (const auto& s : childData.m1ShapeBoxes) {
      transformBoxInline(s[0], s[1], s[2], s[3], ox, oy, orient, nL, nB, nR, nT);
      out.m1ShapeBoxes.push_back({{nL, nB, nR, nT}});
    }
    for (const auto& p : childData.m1PinFigBoxes) {
      transformBoxInline(p.first[0], p.first[1], p.first[2], p.first[3], ox, oy, orient, nL, nB, nR, nT);
      out.m1PinFigBoxes.push_back({{nL, nB, nR, nT}, p.second});
    }
  }
}

// Non-recursive version (backward compat for blocks known to be flat)
static inline void buildBlockM1Data(BlockM1Data& out, oaBlock* block, oaLayerNum m1LayerNum, oaPurposeNum m1PinPurposeNum) {
  out.m1ShapeBoxes.clear(); out.m1PinFigBoxes.clear();
  collectBlockLocalM1(out, block, m1LayerNum, m1PinPurposeNum);
}

static inline BlockM1Data& getOrBuildBlockM1Data(oaBlock* block, oaLayerNum m1LayerNum, oaPurposeNum m1PinPurposeNum, BlockM1Cache& cache) {
  auto it = cache.find(block);
  if (it != cache.end()) return it->second;
  BlockM1Data d; buildBlockM1Data(d, block, m1LayerNum, m1PinPurposeNum);
  cache[block] = std::move(d);
  return cache[block];
}

// ============================================================================
// SA-friendly flattened M1
// ============================================================================
struct InstanceM1Record {
  oaInst* inst;
  oaBlock* masterBlock;
  oaLayerNum m1LayerNum;
  oaPurposeNum m1PinPurposeNum;
};

struct FlatM1Context {
  BlockM1Cache blockM1Cache;
  std::vector<InstanceM1Record> instRecords;
  bool initialized = false;
};

static inline void flattenM1Init(oaBlock* topBlock, oaLayerNum m1LayerNum, oaPurposeNum m1PinPurposeNum,
    MasterDesignCache& masterCache, oaDesign* (*openDesignFn)(const std::string&, const std::string&, const std::string&),
    FlatM1Context& ctx) {
  ctx.blockM1Cache.reserve(256); ctx.instRecords.clear();
  // Top-level block: only local shapes (instances handled separately below)
  getOrBuildBlockM1Data(topBlock, m1LayerNum, m1PinPurposeNum, ctx.blockM1Cache);
  oaIter<oaInst> instIter(topBlock->getInsts());
  while (oaInst* inst = instIter.getNext()) {
    oaDesign* master = getMasterDesign(masterCache, inst, openDesignFn, nullptr);
    if (!master || !master->getTopBlock() || !master->getTopBlock()->isValid()) continue;
    oaBlock* childBlock = master->getTopBlock();
    // Recursively collect M1 from all hierarchy levels within each instance
    auto it = ctx.blockM1Cache.find(childBlock);
    if (it == ctx.blockM1Cache.end()) {
      BlockM1Data d;
      buildBlockM1DataRecursive(d, childBlock, m1LayerNum, m1PinPurposeNum, masterCache, openDesignFn);
      ctx.blockM1Cache[childBlock] = std::move(d);
    }
    ctx.instRecords.push_back({inst, childBlock, m1LayerNum, m1PinPurposeNum});
  }
  ctx.initialized = true;
}

static inline void flattenM1Rebuild(oaBlock* topBlock, FlatM1Context& ctx,
    std::vector<std::array<oaCoord, 4>>& flatBoxes) {
  flatBoxes.clear();
  BlockM1Data& topData = ctx.blockM1Cache[topBlock];
  oaCoord nL, nB, nR, nT;
  for (const auto& s : topData.m1ShapeBoxes) flatBoxes.push_back(s);
  for (const auto& p : topData.m1PinFigBoxes) flatBoxes.push_back(p.first);
  for (const auto& rec : ctx.instRecords) {
    oaPoint origin; rec.inst->getOrigin(origin);
    oaCoord ox = origin.x(), oy = origin.y();
    oaOrientEnum orient = static_cast<oaOrientEnum>(static_cast<oaOrient>(rec.inst->getOrient()));
    BlockM1Data& childData = ctx.blockM1Cache[rec.masterBlock];
    for (const auto& s : childData.m1ShapeBoxes) {
      transformBoxInline(s[0], s[1], s[2], s[3], ox, oy, orient, nL, nB, nR, nT);
      flatBoxes.push_back({{nL, nB, nR, nT}});
    }
    for (const auto& p : childData.m1PinFigBoxes) {
      transformBoxInline(p.first[0], p.first[1], p.first[2], p.first[3], ox, oy, orient, nL, nB, nR, nT);
      flatBoxes.push_back({{nL, nB, nR, nT}});
    }
  }
}

static inline void flattenM1ShapesToTop(oaBlock* block, oaLayerNum m1LayerNum, oaPurposeNum m1PinPurposeNum,
    MasterDesignCache& masterCache, oaDesign* (*openDesignFn)(const std::string&, const std::string&, const std::string&),
    FlatM1Context& ctx, std::vector<std::array<oaCoord, 4>>& flatBoxes) {
  if (!ctx.initialized) flattenM1Init(block, m1LayerNum, m1PinPurposeNum, masterCache, openDesignFn, ctx);
  flattenM1Rebuild(block, ctx, flatBoxes);
}

// ============================================================================
// M1 overlap check (excludes the current net's own pin shapes)
//   ownPins: the pins of the net being evaluated — if an overlapping M1 shape
//   exactly matches one of these bboxes, it's the net's own pin, not a blocker.
// ============================================================================
static inline bool anyFlatM1Overlap(const std::vector<std::array<oaCoord, 4>>& flatM1,
    oaCoord qL, oaCoord qB, oaCoord qR, oaCoord qT,
    const std::vector<PinBbox>& ownPins) {
  for (const auto& b : flatM1) {
    if (b[2] >= qL && b[0] <= qR && b[3] >= qB && b[1] <= qT) {
      bool isOwnPin = false;
      for (const auto& p : ownPins) {
        if (b[0] == p.llx && b[1] == p.lly && b[2] == p.urx && b[3] == p.ury) {
          isOwnPin = true; break;
        }
      }
      if (!isOwnPin) return true;
    }
  }
  return false;
}

// ============================================================================
// Split X-group into sub-groups
// ============================================================================
static inline std::vector<std::vector<PinBbox>> splitXGroupIntoSubGroups(
    std::vector<PinBbox>& xGroup, oaUInt4 dbuPerUU, const M1AwareParams& params,
    const std::vector<std::array<oaCoord, 4>>& flatM1,
    const std::vector<PinBbox>& allNetPins) {
  if (xGroup.empty()) return {};
  if (xGroup.size() == 1) return { std::move(xGroup) };
  std::sort(xGroup.begin(), xGroup.end(), [](const PinBbox& a, const PinBbox& b) { return a.lly < b.lly; });
  oaCoord tolerance = (dbuPerUU > 0) ? static_cast<oaCoord>(std::max(oaCoord(1), static_cast<oaCoord>(0.001 * dbuPerUU))) : 1;
  std::vector<std::vector<PinBbox>> subGroups;
  std::vector<PinBbox> current;
  current.push_back(xGroup[0]);
  for (size_t i = 1; i < xGroup.size(); i++) {
    const PinBbox& p1 = xGroup[i-1]; const PinBbox& p2 = xGroup[i];
    oaCoord gapH = p2.lly - p1.ury, gapW = p1.urx - p1.llx;
    bool needsCheck = (gapH >= params.drc_minLength) && (static_cast<int64_t>(gapW)*static_cast<int64_t>(gapH) >= static_cast<int64_t>(params.drc_minArea));
    bool isBlocked = false;
    if (needsCheck) {
      oaCoord cx = (p1.llx+p1.urx)/2, gMinY = p1.ury+tolerance, gMaxY = p2.lly-tolerance;
      if (gMinY < gMaxY) isBlocked = anyFlatM1Overlap(flatM1, cx-tolerance, gMinY, cx+tolerance, gMaxY, allNetPins);
    }
    if (isBlocked) { subGroups.push_back(std::move(current)); current.clear(); }
    current.push_back(p2);
  }
  subGroups.push_back(std::move(current));
  return subGroups;
}

// ============================================================================
// Full M1-aware cost for one net
// ============================================================================
static inline double calcM1AwareCostOneNet(
    const std::vector<PinBbox>& pins, oaCoord xWidth, oaCoord yHeight, oaUInt4 dbuPerUU,
    const M1AwareParams& params, const std::vector<std::array<oaCoord, 4>>& flatM1) {
  if (pins.empty() || pins.size() == 1) return 0.0;
  if (dbuPerUU == 0) return 0.0;
  auto xGroups = groupPinsByXCoord(pins, dbuPerUU);
  const double toUU = 1.0 / static_cast<double>(dbuPerUU);

  auto calcColumnCost = [&](const std::vector<std::vector<PinBbox>>& allSub) -> double {
    double m1Vert = calcM1GapsForSubGroups(allSub);
    if (allSub.size() == 1) return m1Vert * toUU;
    oaUInt4 m2Lev = countM2Levels(allSub, dbuPerUU);
    oaCoord effM2 = (xWidth < params.drc_minLength_m2) ? params.drc_minLength_m2 : xWidth;
    double m2Horiz = static_cast<double>(effM2) * static_cast<double>(m2Lev);
    double v1Via = static_cast<double>(allSub.size()) * params.v1ViaCost;
    return m1Vert * toUU + m2Horiz * toUU + (m2Lev > 1 ? static_cast<double>(yHeight) * toUU : 0.0) + v1Via;
  };

  if (xGroups.size() == 1)
    return calcColumnCost(splitXGroupIntoSubGroups(xGroups[0], dbuPerUU, params, flatM1, pins));

  std::vector<std::vector<PinBbox>> allSub;
  for (auto& group : xGroups) {
    if (group.size() > 1) { auto sub = splitXGroupIntoSubGroups(group, dbuPerUU, params, flatM1, pins); for (auto& s : sub) allSub.push_back(std::move(s)); }
    else allSub.push_back(std::move(group));
  }
  return calcColumnCost(allSub);
}

#endif // MCLICK_OA_UTILS_H
