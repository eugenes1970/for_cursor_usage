/*
 * mclick_sa — Simulated Annealing Placement Engine
 *
 * Step 0: Open design via OA, count instances and signal nets.
 *
 * Usage: mclick_sa <cds.lib> <lib> <cell> <view> [options]
 * Build: make mclick_sa
 */

#include "mclick_oa_utils.h"
#include <json/json.h>
#include <random>
#include <numeric>
#include <cassert>
#include <omp.h>
#include <ctime>
#include <fstream>
#include <cstdio>

// ============================================================================
// Section 1: SA Parameters
// ============================================================================
struct SAParams {
    double T_start    = 10.0;
    double T_end      = 0.001;
    double alpha      = 0.0;     // 0 → auto-calculate from quality level
    int    iterPerInst = 2000;  // default; overridden by JSON config or --iter-per-inst

    oaCoord poPitch   = 0;
    oaCoord yLego     = 0;
    int  minPolyPitchMove = 1;

    bool useM1Aware      = false;
    bool areaConstraint  = false;
    bool strictBoundary  = false;
    bool hasBoundary     = false;
    bool skipPostSAAlign = false;
    bool forceNoStrict   = false;  // --no-strict-boundary: override auto-enable
    oaCoord bndLLX = 0, bndLLY = 0, bndURX = 0, bndURY = 0;
    oaCoord targetWidthDBU = 0;
    int     targetRows     = 0;

    int     seed = 0;     // 0 = random seed (use current time)

    double v1ViaCost = 0.053;
    double drc_m1_minArea = 0.0;     // user units (um²), 0 = hardcoded default
    double drc_m1_minLength = 0.0;   // user units (um), 0 = hardcoded default
    double drc_m2_minArea = 0.0;
    double drc_m2_minLength = 0.0;

    std::string constraintFile;
    std::string excludeFile;
    std::string configFile;
    std::string outputView = "layout_placement";
    std::string resultsFile;  // path for results JSON output

    std::unordered_map<std::string, std::string> jsonConstraintKeys;
    std::unordered_set<std::string> jsonExcluded;
    std::vector<std::string> jsonPinMetals;
    std::unordered_set<std::string> jsonPowerNets;
};

// ============================================================================
// Section 2: Instance Data
// ============================================================================
struct PlacementInst {
    oaInst*       oaPtr;
    oaCoord       x, y;
    oaOrientEnum  orient;
    std::array<oaCoord, 4> masterBbox;  // L,B,R,T from instanceBBoxShape
    std::string   name;
    bool          excluded      = false;
    std::string   constraintKey = "-1";
};

// ============================================================================
// Section 3: Net / Pin Data
// ============================================================================
struct PinEntry {
    int instIdx;
    std::array<oaCoord, 4> pinBbox;   // pin bbox in master coords
    std::array<oaCoord, 4> instBbox;  // inst master bbox (for row-Y)
    std::string layer;                // layer name for diagnostics
};

struct NetData {
    std::string name;
    std::vector<PinEntry> pins;
    int fixedIOIdx = -1;  // index into fixedIOPinsByIdx, -1 = no fixed pins
};

// Fixed I/O pin (top-level port pin, absolute coords, never moves)
struct FixedIOPin {
    oaCoord llx, lly, urx, ury;  // absolute pin bbox
    double  instRowY;             // Y for row detection
    int64_t quantizedY;           // round(instRowY) for unique row counting
};

// ============================================================================
// Section 4: Design Data Container
// ============================================================================
// ============================================================================
// Section 4a: Saved Transform (for move undo)
// ============================================================================
struct SavedTransform {
    int           idx;
    oaCoord       x, y;
    oaOrientEnum  orient;
};

// ============================================================================
// Section 4b: Boundary State
// ============================================================================
struct BoundaryState {
    oaCoord minX = 0, maxX = 0, minY = 0, maxY = 0;
    int     minXIdx = -1, maxXIdx = -1, minYIdx = -1, maxYIdx = -1;
};

struct XCacheEntry { oaCoord leftX, rightX; };

struct FlatXCache {
    std::vector<XCacheEntry> data;
    std::vector<bool> valid;
    std::vector<int> active;
    int nInst = 0;

    void init(int numInstances) {
        nInst = numInstances;
        data.resize(numInstances + 2);
        valid.assign(numInstances + 2, false);
        active.reserve(numInstances + 2);
    }
    int idx(int key) const { return key >= 0 ? key : nInst + (-key - 1); }
    XCacheEntry& operator[](int key) {
        int i = idx(key);
        if (!valid[i]) { valid[i] = true; active.push_back(i); }
        return data[i];
    }
    const XCacheEntry& at(int key) const { return data[idx(key)]; }
    void clear() {
        for (int i : active) valid[i] = false;
        active.clear();
    }
};

struct DesignData {
    std::vector<PlacementInst>          instances;
    std::vector<NetData>                nets;
    std::vector<std::vector<int>>       instToNets;   // reverse map
    std::vector<std::array<oaCoord,4>>  flatM1;
    oaUInt4      dbuPerUU = 0;
    M1AwareParams m1Params;

    std::vector<int> movableIndices;
    int              numMovable = 0;

    // Fixed I/O pins: netName → list of fixed pins (top-level ports)
    std::unordered_map<std::string, std::vector<FixedIOPin>> fixedIOPins;
    std::vector<std::vector<FixedIOPin>> fixedIOPinsByIdx;  // fast indexed access
    int fixedIOPinCount = 0;

    // Row map: instIdx → physical bottom Y
    std::vector<oaCoord> rowY;

    // Boundary tracking
    BoundaryState boundary;

    // SA state
    std::vector<double> netCosts;       // per-net cost (mutable)
    double currentCost = 0;
    double bestCost    = 0;
    std::vector<SavedTransform> bestPlacement;  // snapshot of best
    std::vector<double> bestNetCosts;
    int swapCount = 0, vertCount = 0, horizCount = 0, rowSwapCount = 0;

    // For M1 rebuild: map oaInst* → index into instances[]
    std::unordered_map<oaInst*, int> instPtrToIdx;

    // Reusable XCache for row sorting/legalization (avoids per-call hash map allocation)
    FlatXCache xCache;
};

// ============================================================================
// Section 4c: Physical Bbox & Row Helpers
// ============================================================================
static inline void getInstBbox(const PlacementInst& pi,
        oaCoord& L, oaCoord& B, oaCoord& R, oaCoord& T) {
    transformBoxInline(pi.masterBbox[0], pi.masterBbox[1],
                       pi.masterBbox[2], pi.masterBbox[3],
                       pi.x, pi.y, pi.orient, L, B, R, T);
}

static inline oaCoord getInstRowY(const PlacementInst& pi) {
    oaCoord L, B, R, T;
    getInstBbox(pi, L, B, R, T);
    return B;
}

static inline bool sameRow(oaCoord a, oaCoord b) {
    return std::abs(a - b) <= 1;
}

static oaCoord autoDetectYLego(const DesignData& dd) {
    for (int i : dd.movableIndices) {
        oaCoord L, B, R, T;
        getInstBbox(dd.instances[i], L, B, R, T);
        oaCoord h = T - B;
        if (h > 0) return h;
    }
    return 0;
}

static oaCoord getTotalMovableWidth(const DesignData& dd) {
    oaCoord total = 0;
    for (int i : dd.movableIndices) {
        oaCoord L, B, R, T;
        getInstBbox(dd.instances[i], L, B, R, T);
        total += (R - L);
    }
    return total;
}

// Build row map for all instances
static void buildRowMap(DesignData& dd) {
    dd.rowY.resize(dd.instances.size());
    for (size_t i = 0; i < dd.instances.size(); i++)
        dd.rowY[i] = getInstRowY(dd.instances[i]);
}

// Get all instances in a given row
static std::vector<int> getInstancesInRow(const DesignData& dd, oaCoord targetY) {
    std::vector<int> result;
    for (size_t i = 0; i < dd.instances.size(); i++) {
        if (sameRow(dd.rowY[i], targetY))
            result.push_back(static_cast<int>(i));
    }
    return result;
}

// Get sorted unique row Y values (non-excluded instances only)
static std::vector<oaCoord> getAllUniqueRowYs(const DesignData& dd) {
    std::set<oaCoord> seen;
    for (int i : dd.movableIndices)
        seen.insert(dd.rowY[i]);
    return std::vector<oaCoord>(seen.begin(), seen.end());
}

// ============================================================================
// Section 4d: Boundary Tracking
// ============================================================================
static void initBoundary(BoundaryState& bs, const DesignData& dd) {
    bs.minX = INT32_MAX; bs.maxX = INT32_MIN;
    bs.minY = INT32_MAX; bs.maxY = INT32_MIN;
    bs.minXIdx = bs.maxXIdx = bs.minYIdx = bs.maxYIdx = -1;
    for (int i = 0; i < static_cast<int>(dd.instances.size()); i++) {
        if (dd.instances[i].excluded) continue;
        oaCoord L, B, R, T;
        getInstBbox(dd.instances[i], L, B, R, T);
        if (L < bs.minX) { bs.minX = L; bs.minXIdx = i; }
        if (R > bs.maxX) { bs.maxX = R; bs.maxXIdx = i; }
        if (B < bs.minY) { bs.minY = B; bs.minYIdx = i; }
        if (T > bs.maxY) { bs.maxY = T; bs.maxYIdx = i; }
    }
}

static void fastUpdateBoundary(BoundaryState& bs, const DesignData& dd,
        const std::vector<int>& movedIdxs) {
    for (int i : movedIdxs) {
        if (dd.instances[i].excluded) continue;
        oaCoord L, B, R, T;
        getInstBbox(dd.instances[i], L, B, R, T);
        if (L < bs.minX) { bs.minX = L; bs.minXIdx = i; }
        if (R > bs.maxX) { bs.maxX = R; bs.maxXIdx = i; }
        if (B < bs.minY) { bs.minY = B; bs.minYIdx = i; }
        if (T > bs.maxY) { bs.maxY = T; bs.maxYIdx = i; }
    }
}

static void incrementalUpdateBoundary(BoundaryState& bs, const DesignData& dd,
        const std::vector<int>& movedIdxs) {
    bool needMinX = false, needMaxX = false, needMinY = false, needMaxY = false;
    for (int i : movedIdxs) {
        if (i == bs.minXIdx) needMinX = true;
        if (i == bs.maxXIdx) needMaxX = true;
        if (i == bs.minYIdx) needMinY = true;
        if (i == bs.maxYIdx) needMaxY = true;
        if (dd.instances[i].excluded) continue;
        oaCoord L, B, R, T;
        getInstBbox(dd.instances[i], L, B, R, T);
        if (L < bs.minX) { bs.minX = L; bs.minXIdx = i; needMinX = false; }
        if (R > bs.maxX) { bs.maxX = R; bs.maxXIdx = i; needMaxX = false; }
        if (B < bs.minY) { bs.minY = B; bs.minYIdx = i; needMinY = false; }
        if (T > bs.maxY) { bs.maxY = T; bs.maxYIdx = i; needMaxY = false; }
    }
    if (needMinX || needMaxX || needMinY || needMaxY) {
        if (needMinX) { bs.minX = INT32_MAX; bs.minXIdx = -1; }
        if (needMaxX) { bs.maxX = INT32_MIN; bs.maxXIdx = -1; }
        if (needMinY) { bs.minY = INT32_MAX; bs.minYIdx = -1; }
        if (needMaxY) { bs.maxY = INT32_MIN; bs.maxYIdx = -1; }
        for (int i = 0; i < static_cast<int>(dd.instances.size()); i++) {
            if (dd.instances[i].excluded) continue;
            oaCoord L, B, R, T;
            getInstBbox(dd.instances[i], L, B, R, T);
            if (needMinX && L < bs.minX) { bs.minX = L; bs.minXIdx = i; }
            if (needMaxX && R > bs.maxX) { bs.maxX = R; bs.maxXIdx = i; }
            if (needMinY && B < bs.minY) { bs.minY = B; bs.minYIdx = i; }
            if (needMaxY && T > bs.maxY) { bs.maxY = T; bs.maxYIdx = i; }
        }
    }
}

static bool checkBoundaryViolation(const BoundaryState& bs, const SAParams& p) {
    if (p.strictBoundary && p.hasBoundary) {
        if (bs.minX < p.bndLLX || bs.maxX > p.bndURX) return true;
        if (bs.minY < p.bndLLY || bs.maxY > p.bndURY) return true;
    } else {
        if (p.targetWidthDBU > 0 && (bs.maxX - bs.minX) > p.targetWidthDBU)
            return true;
        if (p.targetRows > 0 && p.yLego > 0) {
            oaCoord targetH = static_cast<oaCoord>(p.targetRows) * p.yLego;
            if ((bs.maxY - bs.minY) > targetH) return true;
        }
    }
    return false;
}

// Constraint check: can instance move to target row?
static bool canInstanceMoveToRow(const DesignData& dd, int instIdx, oaCoord targetRowY) {
    const std::string& movingKey = dd.instances[instIdx].constraintKey;
    if (movingKey == "-1") return true;
    for (size_t i = 0; i < dd.instances.size(); i++) {
        if (static_cast<int>(i) == instIdx) continue;
        if (sameRow(dd.rowY[i], targetRowY)) {
            const std::string& refKey = dd.instances[i].constraintKey;
            if (refKey == "-1") continue;
            return movingKey == refKey;
        }
    }
    return true;
}

// ============================================================================
// Section 4e: Orientation Flip (matches SKILL nvMclickAlibRandomFlipOrientation)
//
// Flip map: R0 <-> MY,  MX <-> R180
// After flipping, recalculate origin so physical bbox LL stays at the same position.
// ============================================================================
static inline oaOrientEnum flipOrient(oaOrientEnum o) {
    switch (o) {
        case oacR0:   return oacMY;
        case oacMY:   return oacR0;
        case oacMX:   return oacR180;
        case oacR180: return oacMX;
        default:      return o;
    }
}

// Given a desired physical LL position and new orient, compute the origin (x,y)
// that produces that physical LL. Matches SKILL lines 1344-1364.
static void setOriginForOrient(PlacementInst& pi, oaOrientEnum newOrient,
        oaCoord physLLX, oaCoord physLLY) {
    oaCoord mL = pi.masterBbox[0], mB = pi.masterBbox[1];
    oaCoord mR = pi.masterBbox[2], mT = pi.masterBbox[3];
    switch (newOrient) {
        case oacR0:   pi.x = physLLX - mL; pi.y = physLLY - mB; break;
        case oacMX:   pi.x = physLLX - mL; pi.y = physLLY + mT; break;
        case oacMY:   pi.x = physLLX + mR; pi.y = physLLY - mB; break;
        case oacR180: pi.x = physLLX + mR; pi.y = physLLY + mT; break;
        default:      pi.x = physLLX - mL; pi.y = physLLY - mB; break;
    }
    pi.orient = newOrient;
}

// Apply random flip with 50% probability. Matches SKILL:
//   when(random(2) == 1 ...)
// Preserves physical LL position.
static void applyRandomFlip(PlacementInst& pi) {
    if (random() % 2 != 1) return;  // 50% chance — no flip
    // Get current physical LL
    oaCoord pL, pB, pR, pT;
    getInstBbox(pi, pL, pB, pR, pT);
    // Compute new orient and set origin to preserve physical LL
    setOriginForOrient(pi, flipOrient(pi.orient), pL, pB);
}

// Apply random flip to a PROPOSED transform (not the instance's current state).
// This matches SKILL nvMclickAlibRandomFlipOrientation which takes a proposedTransform
// and returns the final transform without modifying the instance.
// We apply the proposed transform temporarily, flip, then read the result.
static void applyRandomFlipToProposed(PlacementInst& pi,
        oaCoord propX, oaCoord propY, oaOrientEnum propOrient) {
    pi.x = propX; pi.y = propY; pi.orient = propOrient;
    oaCoord pL, pB, pR, pT;
    getInstBbox(pi, pL, pB, pR, pT);
    oaOrientEnum finalOrient = propOrient;
    if (random() % 2 == 1)
        finalOrient = flipOrient(propOrient);
    // Set origin for final orient, preserving physical LL
    setOriginForOrient(pi, finalOrient, pL, pB);
}

// ============================================================================
// Section 4f: Save / Restore Transforms
// ============================================================================
static std::vector<SavedTransform> saveRowTransforms(
        const DesignData& dd, oaCoord rowY) {
    std::vector<SavedTransform> out;
    for (size_t i = 0; i < dd.instances.size(); i++) {
        if (sameRow(dd.rowY[i], rowY))
            out.push_back({static_cast<int>(i), dd.instances[i].x,
                           dd.instances[i].y, dd.instances[i].orient});
    }
    return out;
}

static void appendSaves(std::vector<SavedTransform>& dst,
        const std::vector<SavedTransform>& src) {
    for (const auto& s : src) {
        bool dup = false;
        for (const auto& d : dst) if (d.idx == s.idx) { dup = true; break; }
        if (!dup) dst.push_back(s);
    }
}

static void restoreTransforms(DesignData& dd,
        const std::vector<SavedTransform>& saves) {
    for (const auto& s : saves) {
        PlacementInst& pi = dd.instances[s.idx];
        pi.x = s.x; pi.y = s.y; pi.orient = s.orient;
    }
}

// ============================================================================
// Section 4g: Write Back to OA
// ============================================================================
static void writeAllBackToOA(DesignData& dd) {
    for (size_t i = 0; i < dd.instances.size(); i++) {
        PlacementInst& pi = dd.instances[i];
        pi.oaPtr->setOrigin(oaPoint(pi.x, pi.y));
        pi.oaPtr->setOrient(oaOrient(pi.orient));
    }
}

// ============================================================================
// Section 4h: Get Instances In Row Sorted + X Cache
// ============================================================================

static std::vector<int> getInstancesInRowSorted(const DesignData& dd,
        oaCoord targetY, FlatXCache& xCache) {
    xCache.clear();
    std::vector<int> insts;

    // Collect all instances in this row (movable + excluded)
    for (size_t i = 0; i < dd.instances.size(); i++) {
        if (sameRow(dd.rowY[i], targetY)) {
            oaCoord L, B, R, T;
            getInstBbox(dd.instances[i], L, B, R, T);
            xCache[static_cast<int>(i)] = {L, R};
            insts.push_back(static_cast<int>(i));
        }
    }

    // Sort by leftX
    std::sort(insts.begin(), insts.end(), [&](int a, int b) {
        return xCache[a].leftX < xCache[b].leftX;
    });
    return insts;
}

// Version that accounts for moved instances (rowMap might be stale)
static std::vector<int> getInstancesInRowSortedAfterMove(DesignData& dd,
        oaCoord targetY, const std::vector<SavedTransform>& moved,
        FlatXCache& xCache) {
    xCache.clear();
    std::vector<int> insts;
    std::unordered_set<int> movedSet;
    for (const auto& s : moved) movedSet.insert(s.idx);

    for (size_t i = 0; i < dd.instances.size(); i++) {
        // Check if instance might be in this row
        bool candidate = sameRow(dd.rowY[i], targetY) || movedSet.count(static_cast<int>(i));
        if (!candidate) continue;
        // Compute fresh physical Y
        oaCoord L, B, R, T;
        getInstBbox(dd.instances[i], L, B, R, T);
        if (sameRow(B, targetY)) {
            xCache[static_cast<int>(i)] = {L, R};
            insts.push_back(static_cast<int>(i));
        }
    }

    std::sort(insts.begin(), insts.end(), [&](int a, int b) {
        return xCache[a].leftX < xCache[b].leftX;
    });
    return insts;
}

// ============================================================================
// Section 4i: Row Legalization (Cascade)
//   Matches SKILL nvMclickAlibLegalizeRowCascade (lines 2232-2351)
// ============================================================================
static void legalizeRowCascade(DesignData& dd,
        const std::vector<int>& sortedInsts,
        FlatXCache& xCache,
        const SAParams& p) {

    if (sortedInsts.empty()) return;

    oaCoord minPolyPitchJump = p.minPolyPitchMove * p.poPitch;

    // Build working list (may include virtual boundary anchors)
    // Sentinel: -1 = left boundary anchor, -2 = right boundary anchor
    std::vector<int> workList;
    if (p.hasBoundary) {
        workList.push_back(-1);
        xCache[-1] = {p.bndLLX, p.bndLLX};
    }
    for (int idx : sortedInsts) workList.push_back(idx);
    if (p.hasBoundary) {
        workList.push_back(-2);
        xCache[-2] = {p.bndURX, p.bndURX};
    }

    if (workList.size() < 2) return;

    oaCoord prevRight = xCache[workList[0]].rightX;

    for (size_t i = 1; i < workList.size(); i++) {
        int currIdx = workList[i];
        oaCoord currLeft = xCache[currIdx].leftX;
        oaCoord currRight = xCache[currIdx].rightX;

        // Only movable instances can be shifted (not excluded, not anchors)
        bool isMovable = (currIdx >= 0 && !dd.instances[currIdx].excluded);
        oaCoord shift = 0;

        if (prevRight > currLeft && std::abs(prevRight - currLeft) > 1) {
            // CASE 1: Overlap — push right
            if (isMovable) shift = prevRight - currLeft;
        } else if (minPolyPitchJump > 0 && isMovable) {
            // CASE 2: Gap — snap to nearest poly pitch multiple
            oaCoord gap = currLeft - prevRight;
            if (gap > 1) {
                oaCoord floorMult = (gap / minPolyPitchJump) * minPolyPitchJump;
                oaCoord remainder = gap - floorMult;
                if (remainder != 0) {
                    oaCoord ceilMult = floorMult + minPolyPitchJump;
                    oaCoord distToFloor = gap - floorMult;
                    oaCoord distToCeil  = ceilMult - gap;
                    if (distToFloor < distToCeil)
                        shift = -(distToFloor);  // shift left (negative)
                    else
                        shift = distToCeil;       // shift right (positive)
                }
            }
        }

        if (shift != 0 && isMovable) {
            dd.instances[currIdx].x += shift;
            // Recompute bbox and update cache
            oaCoord L, B, R, T;
            getInstBbox(dd.instances[currIdx], L, B, R, T);
            xCache[currIdx] = {L, R};
            currLeft = L;
            currRight = R;
        }

        prevRight = currRight;
    }
}

// ============================================================================
// Section 4j: Swap Move (matches SKILL nvMclickAlibPerformSwapMove lines 1378-1449)
//
// 1. Pick two random movable instances
// 2. Constraint check if rows differ
// 3. Save transforms of all instances in both rows
// 4. Swap transforms, apply random flip to each
// 5. Legalize both rows
// Returns undo list (empty if rejected by constraints)
// ============================================================================
static std::vector<SavedTransform> performSwapMove(
        DesignData& dd, const SAParams& p) {
    int N = dd.numMovable;
    if (N < 2) return {};

    // Pick two random movable instances (POSIX random — matches SKILL)
    int mi1 = random() % N, mi2;
    do { mi2 = random() % N; } while (mi2 == mi1);
    int i1 = dd.movableIndices[mi1];
    int i2 = dd.movableIndices[mi2];

    PlacementInst& p1 = dd.instances[i1];
    PlacementInst& p2 = dd.instances[i2];
    oaCoord rowA = dd.rowY[i1];
    oaCoord rowB = dd.rowY[i2];

    // Constraint check when rows differ
    if (!sameRow(rowA, rowB) && p1.constraintKey != "-1") {
        if (!canInstanceMoveToRow(dd, i1, rowB)) return {};
    }

    // Save original transforms before swap
    oaCoord ox1 = p1.x, oy1 = p1.y; oaOrientEnum oo1 = p1.orient;
    oaCoord ox2 = p2.x, oy2 = p2.y; oaOrientEnum oo2 = p2.orient;

    // Save transforms for both rows (undo list)
    std::vector<SavedTransform> undo = saveRowTransforms(dd, rowA);
    if (!sameRow(rowA, rowB))
        appendSaves(undo, saveRowTransforms(dd, rowB));

    // Swap: inst1 gets inst2's old transform, inst2 gets inst1's old transform
    // Then apply random flip to each (matching SKILL lines 1418-1428)
    applyRandomFlipToProposed(p1, ox2, oy2, oo2);
    applyRandomFlipToProposed(p2, ox1, oy1, oo1);

    // Legalize row A (using after-move row finding since instances moved)
    auto rowAInsts = getInstancesInRowSortedAfterMove(dd, rowA, undo, dd.xCache);
    legalizeRowCascade(dd, rowAInsts, dd.xCache, p);

    // Legalize row B if different
    if (!sameRow(rowA, rowB)) {
        auto rowBInsts = getInstancesInRowSortedAfterMove(dd, rowB, undo, dd.xCache);
        legalizeRowCascade(dd, rowBInsts, dd.xCache, p);
    }

    return undo;
}

// ============================================================================
// Section 4k: Horizontal Move
//   (matches SKILL nvMclickAlibPerformHorizontalMoveWithLegalization lines 1458-1476
//    + nvMclickAlibPerformHorizontalMove lines 2386-2426)
// ============================================================================
static std::vector<SavedTransform> performHorizontalMove(
        DesignData& dd, const SAParams& p, oaCoord totalWidth) {
    int N = dd.numMovable;
    if (N < 1) return {};

    // Pick random instance
    int mi = random() % N;
    int idx = dd.movableIndices[mi];
    PlacementInst& pi = dd.instances[idx];

    // Compute shift: poPitch × random(1..maxMult) × direction
    oaCoord step = p.poPitch > 0 ? p.poPitch : 1;
    int maxMult = (totalWidth > 0 && step > 0)
        ? std::max(1, static_cast<int>(totalWidth / step)) : 1;
    int mult = (random() % maxMult) + 1;
    int dir = (random() % 2 == 0) ? -1 : 1;

    // Save row transforms
    oaCoord rowY = dd.rowY[idx];
    std::vector<SavedTransform> undo = saveRowTransforms(dd, rowY);

    // Apply shift
    pi.x += step * mult * dir;

    // Apply random flip
    applyRandomFlip(pi);

    // Legalize the row
    auto sorted = getInstancesInRowSortedAfterMove(dd, rowY, undo, dd.xCache);
    legalizeRowCascade(dd, sorted, dd.xCache, p);

    return undo;
}

// ============================================================================
// Section 4l: Vertical Move
//   (matches SKILL nvMclickAlibPerformVerticalMoveWithLegalization lines 1485-1530
//    + nvMclickAlibPerformVerticalMove lines 2357-2383)
//
// 1. Pick random instance
// 2. Compute target Y: origY + yLego × random(1..N) × ±1
// 3. Constraint check (if moving to different row)
// 4. Save transforms of moving instance + all instances in target row
// 5. Apply vertical shift (keep X and orient)
// 6. Legalize target row
// Returns undo list (empty if rejected by constraints)
// ============================================================================
static std::vector<SavedTransform> performVerticalMove(
        DesignData& dd, const SAParams& p) {
    int N = dd.numMovable;
    if (N < 1 || p.yLego <= 0) return {};

    // Pick random instance
    int mi = random() % N;
    int idx = dd.movableIndices[mi];
    PlacementInst& pi = dd.instances[idx];

    // Get current physical Y
    oaCoord origY = getInstRowY(pi);

    // Compute step: yLego × random(1..N) × direction
    // Matches SKILL: moveDirection = if(random(2)==0 then -1 else 1)
    //                actualStepSize = yLego * (random(length(areaInstances)) + 1) * moveDirection
    int dir = (random() % 2 == 0) ? -1 : 1;
    int mult = (random() % N) + 1;
    oaCoord actualStep = p.yLego * mult * dir;
    oaCoord targetY = origY + actualStep;

    // Constraint check before moving
    if (!sameRow(origY, targetY) && pi.constraintKey != "-1") {
        if (!canInstanceMoveToRow(dd, idx, targetY)) return {};
    }

    // Compute the target row Y for the instance after move
    // SKILL: sourceRowY = yCoord(lowerLeft(instBboxTransform)) + actualStepSize
    oaCoord sourceRowY = origY + actualStep;

    // Save transforms: the moving instance + all instances already in target row
    std::vector<SavedTransform> undo;
    undo.push_back({idx, pi.x, pi.y, pi.orient});

    // Save instances in the target row
    auto targetRowInsts = getInstancesInRow(dd, sourceRowY);
    for (int ti : targetRowInsts) {
        if (ti != idx) {
            undo.push_back({ti, dd.instances[ti].x,
                            dd.instances[ti].y, dd.instances[ti].orient});
        }
    }

    // Apply the move: shift Y, keep X and orient
    // SKILL: inst~>transform = list(list(xCoord(inst~>xy) targetRow) orient)
    // targetRow = yCoord(inst~>xy) + actualStepSize
    pi.y += actualStep;

    // Legalize the target row
    auto sorted = getInstancesInRowSortedAfterMove(dd, sourceRowY, undo, dd.xCache);
    legalizeRowCascade(dd, sorted, dd.xCache, p);

    return undo;
}

// ============================================================================
// Section 4m: Row Swap Move
//   (matches SKILL nvMclickAlibPerformRowSwapMove lines 2439-2506)
//
// 1. Pick two different random rows
// 2. Save transforms of all instances in both rows
// 3. Swap Y: row1 instances move to row2, row2 instances move to row1
// 4. No legalization needed (X positions unchanged)
// Returns undo list (empty if < 2 rows or same row picked)
// ============================================================================
static std::vector<SavedTransform> performRowSwapMove(
        DesignData& dd) {
    auto rows = getAllUniqueRowYs(dd);
    if (rows.size() < 2) return {};

    int numRows = static_cast<int>(rows.size());
    int ri1 = random() % numRows;
    int ri2 = random() % numRows;
    // Retry once if same row (matches SKILL)
    if (ri1 == ri2) ri2 = random() % numRows;
    if (ri1 == ri2) return {};

    oaCoord row1Y = rows[ri1], row2Y = rows[ri2];

    // Get instances in each row
    auto insts1 = getInstancesInRow(dd, row1Y);
    auto insts2 = getInstancesInRow(dd, row2Y);
    if (insts1.empty() || insts2.empty()) return {};

    oaCoord deltaY = row2Y - row1Y;

    // Save transforms of all instances in both rows
    std::vector<SavedTransform> undo;
    for (int i : insts1)
        undo.push_back({i, dd.instances[i].x, dd.instances[i].y, dd.instances[i].orient});
    for (int i : insts2)
        undo.push_back({i, dd.instances[i].x, dd.instances[i].y, dd.instances[i].orient});

    // Swap: row1 instances move down by deltaY, row2 move up
    for (int i : insts1) dd.instances[i].y += deltaY;
    for (int i : insts2) dd.instances[i].y -= deltaY;

    return undo;
}

// ============================================================================
// Section 4n: Rebuild FlatM1 from in-memory instance positions
//   Uses dd.instances[].x/y/orient instead of OA oaInst->getOrigin()
//   Call after accepted moves to keep M1 blockage detection accurate
// ============================================================================
static void rebuildFlatM1FromArrays(DesignData& dd, oaBlock* topBlock,
        FlatM1Context& ctx) {
    dd.flatM1.clear();
    // Top-level M1 shapes (don't move)
    BlockM1Data& topData = ctx.blockM1Cache[topBlock];
    for (const auto& s : topData.m1ShapeBoxes) dd.flatM1.push_back(s);
    for (const auto& p : topData.m1PinFigBoxes) dd.flatM1.push_back(p.first);
    // Instance M1 shapes (use our in-memory positions)
    oaCoord nL, nB, nR, nT;
    for (const auto& rec : ctx.instRecords) {
        auto it = dd.instPtrToIdx.find(rec.inst);
        if (it == dd.instPtrToIdx.end()) continue;
        int idx = it->second;
        oaCoord ox = dd.instances[idx].x;
        oaCoord oy = dd.instances[idx].y;
        oaOrientEnum orient = dd.instances[idx].orient;
        BlockM1Data& childData = ctx.blockM1Cache[rec.masterBlock];
        for (const auto& s : childData.m1ShapeBoxes) {
            transformBoxInline(s[0], s[1], s[2], s[3], ox, oy, orient, nL, nB, nR, nT);
            dd.flatM1.push_back({{nL, nB, nR, nT}});
        }
        for (const auto& fp : childData.m1PinFigBoxes) {
            transformBoxInline(fp.first[0], fp.first[1], fp.first[2], fp.first[3], ox, oy, orient, nL, nB, nR, nT);
            dd.flatM1.push_back({{nL, nB, nR, nT}});
        }
    }
}

// ============================================================================
// Section 5: OA Data Extraction
// ============================================================================
static bool extractDesignData(oaDesign* design, MasterDesignCache& masterCache,
        const SAParams& p, DesignData& dd) {
    oaBlock* block = design->getTopBlock();
    if (!block || !block->isValid()) return false;

    dd.dbuPerUU = block->getDBUPerUU();
    oaNativeNS oaNS;

    // Build power net set (from JSON or default)
    const auto& powerNets = p.jsonPowerNets.empty() ? kPowerNetNames : p.jsonPowerNets;

    // Build pin metals set (from JSON or default)
    std::unordered_set<std::string> pinMetals = kPinMetalLayerNames;
    if (!p.jsonPinMetals.empty()) {
        pinMetals.clear();
        for (const auto& m : p.jsonPinMetals) pinMetals.insert(m);
    }

    // Load exclude list (from file or JSON)
    std::unordered_set<std::string> excludeSet = p.jsonExcluded;
    if (!p.excludeFile.empty()) {
        std::ifstream ef(p.excludeFile);
        std::string line;
        while (std::getline(ef, line)) {
            line = oaUtilTrim(line);
            if (!line.empty() && line[0] != '#') excludeSet.insert(line);
        }
    }

    // Load constraint keys (from file or JSON)
    std::unordered_map<std::string, std::string> constraintMap = p.jsonConstraintKeys;
    if (!p.constraintFile.empty()) {
        std::ifstream cf(p.constraintFile);
        std::string line;
        while (std::getline(cf, line)) {
            line = oaUtilTrim(line);
            if (line.empty() || line[0] == '#') continue;
            auto tokens = oaUtilTokenize(line);
            if (tokens.size() >= 2)
                constraintMap[tokens[0]] = tokens[1];
        }
    }

    // Resolve instance layer for tight bbox
    oaTech* topTech = design->getTech();
    oaLayerNum instLayerNum = resolveInstanceLayerNum(topTech);

    // Build instance array
    InstanceBBoxCache instBBoxCache;
    std::unordered_map<oaInst*, int> instIndexMap;
    {
        oaIter<oaInst> it(block->getInsts());
        while (oaInst* inst = it.getNext()) {
            int idx = static_cast<int>(dd.instances.size());
            instIndexMap[inst] = idx;
            PlacementInst pi;
            pi.oaPtr = inst;
            oaPoint origin; inst->getOrigin(origin);
            pi.x = origin.x(); pi.y = origin.y();
            pi.orient = static_cast<oaOrientEnum>(
                            static_cast<oaOrient>(inst->getOrient()));
            oaString nameStr; inst->getName(oaNS, nameStr);
            pi.name = std::string(nameStr);

            oaDesign* master = getMasterDesign(masterCache, inst,
                                              openDesignSilent, nullptr);
            if (master && master->getTopBlock()) {
                oaString libS, cellS, viewS;
                inst->getLibName(oaNS, libS);
                inst->getCellName(oaNS, cellS);
                inst->getViewName(oaNS, viewS);
                std::string mkey = std::string(libS) + "/" + std::string(cellS)
                                 + "/" + std::string(viewS);
                pi.masterBbox = getInstanceBBoxShapeCached(
                    master->getTopBlock(), instLayerNum, mkey, instBBoxCache);
            }

            if (excludeSet.count(pi.name)) pi.excluded = true;
            auto cit = constraintMap.find(pi.name);
            if (cit != constraintMap.end()) pi.constraintKey = cit->second;

            dd.instances.push_back(std::move(pi));
        }
    }

    // Build movable index list + oaInst* → index map (for M1 rebuild)
    for (int i = 0; i < static_cast<int>(dd.instances.size()); i++) {
        if (!dd.instances[i].excluded)
            dd.movableIndices.push_back(i);
        dd.instPtrToIdx[dd.instances[i].oaPtr] = i;
    }
    dd.numMovable = static_cast<int>(dd.movableIndices.size());

    // Build nets and pin data
    std::vector<std::string> excludedPowerNets;
    {
        oaIter<oaNet> netIter(block->getNets());
        while (oaNet* net = netIter.getNext()) {
            oaString nameStr; net->getName(oaNS, nameStr);
            std::string name(nameStr);
            if (powerNets.count(name)) {
                excludedPowerNets.push_back(name);
                continue;
            }

            NetData nd;
            nd.name = name;
            oaIter<oaInstTerm> it(net->getInstTerms());
            while (oaInstTerm* instTerm = it.getNext()) {
                oaInst* inst = instTerm->getInst();
                auto idxIt = instIndexMap.find(inst);
                if (idxIt == instIndexMap.end()) continue;
                int instIdx = idxIt->second;

                oaDesign* master = getMasterDesign(masterCache, inst,
                                                   openDesignSilent, nullptr);
                if (!master || !master->getTopBlock()) continue;
                oaTerm* term = instTerm->getTerm();
                if (!term || !term->isValid()) continue;
                oaTech* masterTech = master->getTech();
                if (!masterTech) continue;

                oaString libS2, cellS2, viewS2;
                inst->getLibName(oaNS, libS2);
                inst->getCellName(oaNS, cellS2);
                inst->getViewName(oaNS, viewS2);
                std::string mkey2 = std::string(libS2) + "/" + std::string(cellS2)
                                  + "/" + std::string(viewS2);
                std::array<oaCoord,4> instBbox = getInstanceBBoxShapeCached(
                    master->getTopBlock(), instLayerNum, mkey2, instBBoxCache);

                oaIter<oaPin> pinIter(term->getPins());
                while (oaPin* pin = pinIter.getNext()) {
                    oaIter<oaPinFig> figIter(pin->getFigs());
                    while (oaPinFig* fig = figIter.getNext()) {
                        if (!isPinFigShape(fig)) continue;
                        oaLayerNum ln = static_cast<oaShape*>(fig)->getLayerNum();
                        if (ln == 0) continue;
                        std::string layerName = getLayerNameByNum(masterTech, ln);
                        if (pinMetals.find(layerName)
                                == pinMetals.end()) continue;
                        oaBox figBox; fig->getBBox(figBox);
                        PinEntry pe;
                        pe.instIdx = instIdx;
                        pe.pinBbox = {{figBox.left(), figBox.bottom(),
                                       figBox.right(), figBox.top()}};
                        pe.instBbox = instBbox;
                        pe.layer = layerName;
                        nd.pins.push_back(pe);
                    }
                }
            }
            dd.nets.push_back(std::move(nd));
        }
    }

    if (!excludedPowerNets.empty()) {
        std::sort(excludedPowerNets.begin(), excludedPowerNets.end());
        std::cerr << "Excluded power nets (" << excludedPowerNets.size() << "): ";
        for (size_t i = 0; i < excludedPowerNets.size(); i++) {
            if (i) std::cerr << ", ";
            std::cerr << excludedPowerNets[i];
        }
        std::cerr << "\n";
    }

    // Build reverse map: instance → net indices
    dd.instToNets.resize(dd.instances.size());
    for (size_t ni = 0; ni < dd.nets.size(); ni++) {
        std::unordered_set<int> seen;
        for (const auto& pin : dd.nets[ni].pins) {
            if (seen.insert(pin.instIdx).second)
                dd.instToNets[pin.instIdx].push_back(static_cast<int>(ni));
        }
    }

    dd.xCache.init(static_cast<int>(dd.instances.size()));

    return true;
}

// ============================================================================
// Section 5b: Extract Fixed I/O Pins (top-level port pins)
//   Matches SKILL nvMclickExtractFixedPins + nvMclickAlibPreProcessFixedPins
//   These are pins on the cellview boundary (ports), not on any instance.
// ============================================================================
static void extractFixedIOPins(oaDesign* design, DesignData& dd,
        const std::unordered_set<std::string>& pinMetals,
        const std::unordered_set<std::string>& powerNets) {
    oaBlock* block = design->getTopBlock();
    if (!block) return;

    // Use JSON-provided pin metals if available, otherwise fall back to default
    const auto& allowedLayers = pinMetals.empty() ? kPinMetalLayerNames : pinMetals;

    oaNativeNS oaNS;
    int count = 0;

    // Iterate top-level terms (ports)
    oaIter<oaTerm> termIter(block->getTerms());
    while (oaTerm* term = termIter.getNext()) {
        if (!term || !term->isValid()) continue;
        oaNet* net = term->getNet();
        if (!net) continue;
        oaString netNameStr; net->getName(oaNS, netNameStr);
        std::string netName(netNameStr);
        if (powerNets.count(netName)) continue;

        // Iterate pins on this term
        oaIter<oaPin> pinIter(term->getPins());
        while (oaPin* pin = pinIter.getNext()) {
            oaIter<oaPinFig> figIter(pin->getFigs());
            while (oaPinFig* fig = figIter.getNext()) {
                if (!isPinFigShape(fig)) continue;
                oaLayerNum ln = static_cast<oaShape*>(fig)->getLayerNum();
                if (ln == 0) continue;
                oaTech* tech = design->getTech();
                std::string layerName = getLayerNameByNum(tech, ln);
                if (allowedLayers.find(layerName) == allowedLayers.end())
                    continue;

                oaBox figBox; fig->getBBox(figBox);
                FixedIOPin fp;
                fp.llx = figBox.left();
                fp.lly = figBox.bottom();
                fp.urx = figBox.right();
                fp.ury = figBox.top();
                fp.instRowY = static_cast<double>(fp.lly);
                fp.quantizedY = static_cast<int64_t>(
                    std::round(fp.instRowY));

                dd.fixedIOPins[netName].push_back(fp);
                count++;
            }
        }
    }

    dd.fixedIOPinCount = count;
    std::cerr << "Fixed I/O pins: " << count << " pins on "
              << dd.fixedIOPins.size() << " nets\n";
}

// ============================================================================
// Section 5c: Compute Net Cost (from in-memory arrays, supports fixed pins)
//   Used for initial cost and incremental delta-E during SA
// ============================================================================
// Reusable buffer — avoids heap allocation every call (71M calls)
static std::vector<PinBbox> g_pinBboxBuf;

static double calcNetCostFromArrays(const DesignData& dd, int netIdx,
        bool useM1Aware) {
    const NetData& net = dd.nets[netIdx];

    // Reuse buffer (clear doesn't free memory — just resets size to 0)
    g_pinBboxBuf.clear();

    for (const auto& pe : net.pins) {
        const auto& pi = dd.instances[pe.instIdx];
        oaCoord pL, pB, pR, pT;
        transformBoxInline(pe.pinBbox[0], pe.pinBbox[1],
                           pe.pinBbox[2], pe.pinBbox[3],
                           pi.x, pi.y, pi.orient, pL, pB, pR, pT);
        oaCoord iL, iB, iR, iT;
        transformBoxInline(pe.instBbox[0], pe.instBbox[1],
                           pe.instBbox[2], pe.instBbox[3],
                           pi.x, pi.y, pi.orient, iL, iB, iR, iT);
        PinBbox pb;
        pb.llx = pL; pb.lly = pB; pb.urx = pR; pb.ury = pT;
        pb.instRowY = static_cast<double>(iB);
        g_pinBboxBuf.push_back(pb);
    }

    // Add fixed I/O pins (integer index — no string hash)
    if (net.fixedIOIdx >= 0) {
        for (const auto& fp : dd.fixedIOPinsByIdx[net.fixedIOIdx]) {
            PinBbox pb;
            pb.llx = fp.llx; pb.lly = fp.lly;
            pb.urx = fp.urx; pb.ury = fp.ury;
            pb.instRowY = fp.instRowY;
            g_pinBboxBuf.push_back(pb);
        }
    }

    if (g_pinBboxBuf.size() <= 1) return 0.0;

    oaUInt4 dbuPerUU = dd.dbuPerUU;
    if (dbuPerUU == 0) return 0.0;

    if (!useM1Aware) {
        // Inline simple HPWL with flat array for rows (no hash table)
        oaCoord sllx = g_pinBboxBuf[0].llx, slly = g_pinBboxBuf[0].lly;
        oaCoord surx = g_pinBboxBuf[0].urx, sury = g_pinBboxBuf[0].ury;
        int64_t sRows[32]; int snRows = 0;
        { int64_t rk = rowKeyFromInstRowY(g_pinBboxBuf[0].instRowY); sRows[0] = rk; snRows = 1; }
        for (size_t i = 1; i < g_pinBboxBuf.size(); i++) {
            const auto& pb = g_pinBboxBuf[i];
            if (pb.llx < sllx) sllx = pb.llx;
            if (pb.lly < slly) slly = pb.lly;
            if (pb.urx > surx) surx = pb.urx;
            if (pb.ury > sury) sury = pb.ury;
            int64_t rk = rowKeyFromInstRowY(pb.instRowY);
            bool found = false;
            for (int j = 0; j < snRows; j++) if (sRows[j] == rk) { found = true; break; }
            if (!found && snRows < 32) sRows[snRows++] = rk;
        }
        oaCoord xW = surx - sllx, yH = sury - slly;
        if (snRows == 1)
            return static_cast<double>(xW) / static_cast<double>(dbuPerUU);
        double cost = static_cast<double>(xW) * snRows + static_cast<double>(yH);
        return cost / static_cast<double>(dbuPerUU);
    }

    // M1-aware path — flat array for unique rows (no hash table)
    int64_t seenRows[32]; int nSeen = 0;
    oaCoord llx, lly, urx, ury;
    llx = g_pinBboxBuf[0].llx; lly = g_pinBboxBuf[0].lly;
    urx = g_pinBboxBuf[0].urx; ury = g_pinBboxBuf[0].ury;
    {
        int64_t rk0 = rowKeyFromInstRowY(g_pinBboxBuf[0].instRowY);
        seenRows[0] = rk0; nSeen = 1;
    }
    for (size_t i = 1; i < g_pinBboxBuf.size(); i++) {
        const auto& pb = g_pinBboxBuf[i];
        if (pb.llx < llx) llx = pb.llx;
        if (pb.lly < lly) lly = pb.lly;
        if (pb.urx > urx) urx = pb.urx;
        if (pb.ury > ury) ury = pb.ury;
        int64_t rk = rowKeyFromInstRowY(pb.instRowY);
        bool found = false;
        for (int j = 0; j < nSeen; j++) if (seenRows[j] == rk) { found = true; break; }
        if (!found && nSeen < 32) seenRows[nSeen++] = rk;
    }
    oaCoord xW = urx - llx, yH = ury - lly;

    if (nSeen == 1)
        return static_cast<double>(xW) / static_cast<double>(dbuPerUU);

    return calcM1AwareCostOneNet(g_pinBboxBuf, xW, yH, dbuPerUU,
                                 dd.m1Params, dd.flatM1);
}

// Compute all net costs and total
static double calcAllNetCosts(const DesignData& dd, bool useM1Aware,
        std::vector<double>& netCosts) {
    int nNets = static_cast<int>(dd.nets.size());
    netCosts.resize(nNets);
    #pragma omp parallel for schedule(dynamic)
    for (int i = 0; i < nNets; i++)
        netCosts[i] = calcNetCostFromArrays(dd, i, useM1Aware);
    double total = 0;
    for (int i = 0; i < nNets; i++) total += netCosts[i];
    return total;
}

// Incremental delta-E: recalculate only nets connected to moved instances
struct DeltaResult {
    double delta;
    std::vector<std::pair<int,double>> savedNetCosts;  // (netIdx, oldCost)
};

static DeltaResult calcDeltaE(DesignData& dd, bool useM1Aware,
        const std::vector<int>& movedInsts) {
    DeltaResult dr;
    dr.delta = 0;
    std::unordered_set<int> affected;
    for (int idx : movedInsts)
        for (int ni : dd.instToNets[idx])
            affected.insert(ni);

    // Convert to vector for parallel access
    std::vector<int> affectedList(affected.begin(), affected.end());
    int nAffected = static_cast<int>(affectedList.size());

    // Compute new costs in parallel
    std::vector<double> newCosts(nAffected);
    #pragma omp parallel for schedule(dynamic)
    for (int i = 0; i < nAffected; i++)
        newCosts[i] = calcNetCostFromArrays(dd, affectedList[i], useM1Aware);

    // Sequential: save old costs, compute delta, update (not thread-safe)
    dr.savedNetCosts.reserve(nAffected);
    for (int i = 0; i < nAffected; i++) {
        int ni = affectedList[i];
        double oldC = dd.netCosts[ni];
        dr.savedNetCosts.push_back({ni, oldC});
        dr.delta += newCosts[i] - oldC;
        dd.netCosts[ni] = newCosts[i];
    }
    return dr;
}

static void rollbackNetCosts(DesignData& dd, const DeltaResult& dr) {
    for (const auto& p : dr.savedNetCosts)
        dd.netCosts[p.first] = p.second;
}

// Area cost from boundary
static double calcAreaCost(const BoundaryState& bs, oaUInt4 dbuPerUU) {
    if (dbuPerUU == 0) return 0.0;
    double w = static_cast<double>(bs.maxX - bs.minX) / dbuPerUU;
    double h = static_cast<double>(bs.maxY - bs.minY) / dbuPerUU;
    return w * h;
}

// Snapshot best placement
static void snapshotBest(DesignData& dd) {
    dd.bestPlacement.resize(dd.instances.size());
    for (size_t i = 0; i < dd.instances.size(); i++)
        dd.bestPlacement[i] = {static_cast<int>(i),
            dd.instances[i].x, dd.instances[i].y, dd.instances[i].orient};
}

// ============================================================================
// Section 6: CLI and Main
// ============================================================================
// Parse JSON config file into SAParams + design info
static bool parseJsonConfig(const std::string& path, SAParams& p,
        std::string& cdsLib, std::string& libName, std::string& cellName, std::string& viewName,
        bool& writeOA) {
    std::ifstream f(path);
    if (!f.is_open()) { std::cerr << "Cannot open config: " << path << "\n"; return false; }
    Json::Value j;
    Json::CharReaderBuilder rb;
    std::string errs;
    if (!Json::parseFromStream(rb, f, &j, &errs)) {
        std::cerr << "JSON parse error: " << errs << "\n"; return false;
    }

    // design
    if (j.isMember("design")) {
        const Json::Value& d = j["design"];
        if (d.isMember("cdsLib"))   cdsLib   = d["cdsLib"].asString();
        if (d.isMember("libName"))  libName  = d["libName"].asString();
        if (d.isMember("cellName")) cellName = d["cellName"].asString();
        if (d.isMember("viewName")) viewName = d["viewName"].asString();
    }

    // technology
    if (j.isMember("technology")) {
        const Json::Value& t = j["technology"];
        if (t.isMember("poPitch"))          p.poPitch = t["poPitch"].asInt();
        if (t.isMember("minPolyPitchMove")) p.minPolyPitchMove = t["minPolyPitchMove"].asInt();
        if (t.isMember("yLego"))            p.yLego = t["yLego"].asInt();
        if (t.isMember("pinMetals")) {
            p.jsonPinMetals.clear();
            for (const auto& m : t["pinMetals"]) p.jsonPinMetals.push_back(m.asString());
        }
    }

    // drc
    if (j.isMember("drc")) {
        const Json::Value& d = j["drc"];
        if (d.isMember("m1_minArea"))   p.drc_m1_minArea   = d["m1_minArea"].asDouble();
        if (d.isMember("m1_minLength")) p.drc_m1_minLength  = d["m1_minLength"].asDouble();
        if (d.isMember("m2_minArea"))   p.drc_m2_minArea   = d["m2_minArea"].asDouble();
        if (d.isMember("m2_minLength")) p.drc_m2_minLength  = d["m2_minLength"].asDouble();
    }

    // costParams
    if (j.isMember("costParams")) {
        const Json::Value& c = j["costParams"];
        if (c.isMember("m1Aware"))        p.useM1Aware = c["m1Aware"].asBool();
        if (c.isMember("v1ViaCost"))      p.v1ViaCost = c["v1ViaCost"].asDouble();
        if (c.isMember("areaConstraint")) p.areaConstraint = c["areaConstraint"].asBool();
    }

    // saParams
    if (j.isMember("saParams")) {
        const Json::Value& s = j["saParams"];
        if (s.isMember("seed")) p.seed = s["seed"].asInt();
        if (s.isMember("iterPerInst")) p.iterPerInst = s["iterPerInst"].asInt();
        if (s.isMember("T_start")) p.T_start = s["T_start"].asDouble();
        if (s.isMember("T_end")) p.T_end = s["T_end"].asDouble();
        if (s.isMember("alpha")) p.alpha = s["alpha"].asDouble();
    }

    // boundary
    if (j.isMember("boundary")) {
        const Json::Value& b = j["boundary"];
        if (b.isMember("enabled") && b["enabled"].asBool()) {
            p.hasBoundary = true;
            if (b.isMember("llx")) p.bndLLX = b["llx"].asInt();
            if (b.isMember("lly")) p.bndLLY = b["lly"].asInt();
            if (b.isMember("urx")) p.bndURX = b["urx"].asInt();
            if (b.isMember("ury")) p.bndURY = b["ury"].asInt();
            if (b.isMember("strict")) p.strictBoundary = b["strict"].asBool();
            if (b.isMember("targetWidth")) p.targetWidthDBU = b["targetWidth"].asInt();
            if (b.isMember("targetRows"))  p.targetRows = b["targetRows"].asInt();
        }
    }

    // constraintKeys
    if (j.isMember("constraintKeys")) {
        const Json::Value& ck = j["constraintKeys"];
        for (auto it = ck.begin(); it != ck.end(); ++it)
            p.jsonConstraintKeys[it.key().asString()] = (*it).asString();
    }

    // powerNets (from SKILL GLOBALPOWER)
    if (j.isMember("powerNets")) {
        for (const auto& n : j["powerNets"])
            p.jsonPowerNets.insert(n.asString());
    }

    // excludedInstances
    if (j.isMember("excludedInstances")) {
        for (const auto& e : j["excludedInstances"])
            p.jsonExcluded.insert(e.asString());
    }

    // output
    if (j.isMember("output")) {
        const Json::Value& o = j["output"];
        if (o.isMember("writeOA")) writeOA = o["writeOA"].asBool();
        if (o.isMember("outputView")) p.outputView = o["outputView"].asString();
        if (o.isMember("resultsFile")) p.resultsFile = o["resultsFile"].asString();
    }

    std::cerr << "Config loaded from: " << path << "\n";
    return true;
}

// ============================================================================
// Section 7: Helper — cleanup OA resources
// ============================================================================
static void closeAll(oaDesign* design, MasterDesignCache& masterCache,
        std::vector<oaLib*>& libs) {
    if (design) design->close();
    for (auto& kv : masterCache) { try { if (kv.second) kv.second->close(); } catch (...) {} }
    for (auto* l : libs) l->close();
}

// ============================================================================
// Section 7b: Helper — setup M1-aware mode
// ============================================================================
static void setupM1Aware(oaDesign* design, DesignData& dd, const SAParams& p,
        MasterDesignCache& masterCache, FlatM1Context& m1Ctx) {
    oaTech* tech = design->getTech();
    oaLayerNum m1 = getM1LayerNum(tech);
    oaPurposeNum m1pin = getPurposeNum(tech, "pin");
    flattenM1ShapesToTop(design->getTopBlock(), m1, m1pin,
                         masterCache, openDesignSilent, m1Ctx, dd.flatM1);
    oaUInt4 dbu = dd.dbuPerUU;
    if (dbu > 0) {
        double m1L = (p.drc_m1_minLength > 0) ? p.drc_m1_minLength : 0.08;
        double m1A = (p.drc_m1_minArea > 0)   ? p.drc_m1_minArea   : 0.00192;
        double m2L = (p.drc_m2_minLength > 0) ? p.drc_m2_minLength : m1L;
        double m2A = (p.drc_m2_minArea > 0)   ? p.drc_m2_minArea   : 0.00288;
        dd.m1Params.drc_minLength    = static_cast<oaCoord>(m1L * dbu + 0.5);
        dd.m1Params.drc_minArea      = static_cast<oaCoord>(m1A * double(dbu) * dbu + 0.5);
        dd.m1Params.drc_minLength_m2 = static_cast<oaCoord>(m2L * dbu + 0.5);
        dd.m1Params.drc_minArea_m2   = static_cast<oaCoord>(m2A * double(dbu) * dbu + 0.5);
    }
    dd.m1Params.v1ViaCost = p.v1ViaCost;
}

// ============================================================================
// Section 8: Test/dump commands (extracted from main)
// ============================================================================

static void cmdDumpRows(const DesignData& dd, const SAParams& p) {
    auto rows = getAllUniqueRowYs(dd);
    double dbu = static_cast<double>(dd.dbuPerUU);
    std::cout << std::fixed << std::setprecision(4);
    std::cout << "ROWS " << rows.size()
              << "  yLego=" << p.yLego << " (" << p.yLego / dbu << " um)\n";
    for (oaCoord ry : rows) {
        auto insts = getInstancesInRow(dd, ry);
        std::cout << "  rowY=" << ry << " (" << ry / dbu << " um)"
                  << "  instances=" << insts.size() << " [";
        for (size_t j = 0; j < insts.size(); j++) {
            if (j) std::cout << ", ";
            std::cout << dd.instances[insts[j]].name;
        }
        std::cout << "]\n";
    }
    std::cout << "BOUNDARY"
              << " minX=" << dd.boundary.minX << " (" << dd.boundary.minX / dbu << ")"
              << " maxX=" << dd.boundary.maxX << " (" << dd.boundary.maxX / dbu << ")"
              << " minY=" << dd.boundary.minY << " (" << dd.boundary.minY / dbu << ")"
              << " maxY=" << dd.boundary.maxY << " (" << dd.boundary.maxY / dbu << ")"
              << " width=" << (dd.boundary.maxX - dd.boundary.minX)
              << " (" << (dd.boundary.maxX - dd.boundary.minX) / dbu << ")"
              << " height=" << (dd.boundary.maxY - dd.boundary.minY)
              << " (" << (dd.boundary.maxY - dd.boundary.minY) / dbu << ")\n";
}

static void cmdTestFlip(DesignData& dd, const SAParams& p) {
    srandom(p.seed);
    std::cout << "=== TEST: applyRandomFlip + save/restore (seed=" << p.seed << ") ===\n\n";

    int testCount = std::min(5, dd.numMovable);
    for (int t = 0; t < testCount; t++) {
        int idx = dd.movableIndices[t];
        PlacementInst& pi = dd.instances[idx];
        oaCoord bL, bB, bR, bT;
        getInstBbox(pi, bL, bB, bR, bT);
        std::cout << "Instance " << idx << " (" << pi.name << "):\n";
        std::cout << "  BEFORE: origin=(" << pi.x << "," << pi.y
                  << ") orient=" << pi.orient
                  << "  physLL=(" << bL << "," << bB << ")\n";
        SavedTransform saved = {idx, pi.x, pi.y, pi.orient};
        oaCoord pL, pB, pR, pT;
        getInstBbox(pi, pL, pB, pR, pT);
        oaOrientEnum flipped = flipOrient(pi.orient);
        setOriginForOrient(pi, flipped, pL, pB);
        oaCoord aL, aB, aR, aT;
        getInstBbox(pi, aL, aB, aR, aT);
        std::cout << "  AFTER FLIP: origin=(" << pi.x << "," << pi.y
                  << ") orient=" << pi.orient
                  << "  physLL=(" << aL << "," << aB << ")\n";
        bool llMatch = (pL == aL && pB == aB);
        bool sizeMatch = ((pR - pL) == (aR - aL)) && ((pT - pB) == (aT - aB));
        std::cout << "  physLL preserved: " << (llMatch ? "OK" : "FAIL")
                  << "  size preserved: " << (sizeMatch ? "OK" : "FAIL") << "\n";
        pi.x = saved.x; pi.y = saved.y; pi.orient = saved.orient;
        oaCoord rL, rB, rR, rT;
        getInstBbox(pi, rL, rB, rR, rT);
        bool restoreMatch = (rL == bL && rB == bB && rR == bR && rT == bT);
        std::cout << "  RESTORED: origin=(" << pi.x << "," << pi.y
                  << ") orient=" << pi.orient
                  << "  match original: " << (restoreMatch ? "OK" : "FAIL") << "\n\n";
    }

    auto rows = getAllUniqueRowYs(dd);
    if (!rows.empty()) {
        oaCoord testRowY = rows[0];
        std::cout << "=== TEST: saveRowTransforms / restoreTransforms (rowY="
                  << testRowY << ") ===\n";
        auto saved = saveRowTransforms(dd, testRowY);
        std::cout << "  Saved " << saved.size() << " instances in row\n";
        for (const auto& s : saved) dd.instances[s.idx].x += 100;
        std::cout << "  Modified all X by +100\n";
        bool allChanged = true;
        for (const auto& s : saved)
            if (dd.instances[s.idx].x == s.x) allChanged = false;
        std::cout << "  All changed: " << (allChanged ? "OK" : "FAIL") << "\n";
        restoreTransforms(dd, saved);
        bool allRestored = true;
        for (const auto& s : saved) {
            const auto& pi = dd.instances[s.idx];
            if (pi.x != s.x || pi.y != s.y || pi.orient != s.orient)
                allRestored = false;
        }
        std::cout << "  All restored: " << (allRestored ? "OK" : "FAIL") << "\n";
        auto saved2 = saveRowTransforms(dd, rows.back());
        size_t before = saved.size();
        appendSaves(saved, saved2);
        std::cout << "  appendSaves: " << before << " + " << saved2.size()
                  << " → " << saved.size() << " (no duplicates)\n";
    }
}

static void cmdTestSwap(DesignData& dd, SAParams& p, oaDesign* design,
        MasterDesignCache& masterCache, bool writeOA) {
    FlatM1Context m1Ctx;
    if (p.useM1Aware) setupM1Aware(design, dd, p, masterCache, m1Ctx);

    std::vector<double> initNetCosts;
    double initCost = calcAllNetCosts(dd, p.useM1Aware, initNetCosts);
    dd.netCosts = initNetCosts;

    srandom(p.seed);
    std::cout << "=== TEST: performSwapMove (seed=" << p.seed << ") ===\n";
    std::cout << std::fixed << std::setprecision(3);
    std::cout << "Initial cost: " << initCost << "\n\n";

    std::vector<SavedTransform> fullSave;
    for (size_t i = 0; i < dd.instances.size(); i++)
        fullSave.push_back({static_cast<int>(i), dd.instances[i].x,
                            dd.instances[i].y, dd.instances[i].orient});

    srandom(p.seed);
    int pmi1 = random() % dd.numMovable, pmi2;
    do { pmi2 = random() % dd.numMovable; } while (pmi2 == pmi1);
    int pi1 = dd.movableIndices[pmi1], pi2 = dd.movableIndices[pmi2];

    oaCoord w1L, w1B, w1R, w1T, w2L, w2B, w2R, w2T;
    getInstBbox(dd.instances[pi1], w1L, w1B, w1R, w1T);
    getInstBbox(dd.instances[pi2], w2L, w2B, w2R, w2T);

    std::cout << "PICKED: inst[" << pi1 << "] (" << dd.instances[pi1].name
              << ") in rowY=" << dd.rowY[pi1]
              << "  width=" << (w1R - w1L) << "\n";
    std::cout << "    <-> inst[" << pi2 << "] (" << dd.instances[pi2].name
              << ") in rowY=" << dd.rowY[pi2]
              << "  width=" << (w2R - w2L) << "\n";
    std::cout << "  sameRow: " << (sameRow(dd.rowY[pi1], dd.rowY[pi2]) ? "YES" : "NO") << "\n\n";

    std::cout << "BEFORE:\n";
    std::cout << "  " << dd.instances[pi1].name << ": origin=("
              << dd.instances[pi1].x << "," << dd.instances[pi1].y
              << ") orient=" << dd.instances[pi1].orient
              << "  phys=(" << w1L << "," << w1B << "," << w1R << "," << w1T << ")\n";
    std::cout << "  " << dd.instances[pi2].name << ": origin=("
              << dd.instances[pi2].x << "," << dd.instances[pi2].y
              << ") orient=" << dd.instances[pi2].orient
              << "  phys=(" << w2L << "," << w2B << "," << w2R << "," << w2T << ")\n\n";

    srandom(p.seed);
    auto undo = performSwapMove(dd, p);

    if (undo.empty()) {
        std::cout << "SWAP REJECTED by constraint check\n";
    } else {
        getInstBbox(dd.instances[pi1], w1L, w1B, w1R, w1T);
        getInstBbox(dd.instances[pi2], w2L, w2B, w2R, w2T);
        std::cout << "AFTER SWAP + FLIP + LEGALIZE:\n";
        std::cout << "  " << dd.instances[pi1].name << ": origin=("
                  << dd.instances[pi1].x << "," << dd.instances[pi1].y
                  << ") orient=" << dd.instances[pi1].orient
                  << "  phys=(" << w1L << "," << w1B << "," << w1R << "," << w1T << ")\n";
        std::cout << "  " << dd.instances[pi2].name << ": origin=("
                  << dd.instances[pi2].x << "," << dd.instances[pi2].y
                  << ") orient=" << dd.instances[pi2].orient
                  << "  phys=(" << w2L << "," << w2B << "," << w2R << "," << w2T << ")\n\n";

        oaCoord freshA = getInstRowY(dd.instances[pi1]);
        oaCoord freshB = getInstRowY(dd.instances[pi2]);

        auto printRowState = [&](const char* label, oaCoord ry) {
            auto sorted = getInstancesInRowSorted(dd, ry, dd.xCache);
            if (sorted.empty())
                sorted = getInstancesInRowSortedAfterMove(dd, ry, undo, dd.xCache);
            std::cout << label << " (rowY=" << ry << ", " << sorted.size() << " instances):\n";
            bool noOverlaps = true;
            oaCoord prev = 0; bool first = true;
            for (int idx : sorted) {
                oaCoord l = dd.xCache[idx].leftX, r = dd.xCache[idx].rightX;
                oaCoord gap = first ? 0 : l - prev;
                if (!first && gap < -1) noOverlaps = false;
                std::cout << "  " << dd.instances[idx].name
                          << "\tleftX=" << l << "\trightX=" << r
                          << (first ? "" : ("\tgap=" + std::to_string(gap))) << "\n";
                prev = r; first = false;
            }
            std::cout << "  No overlaps: " << (noOverlaps ? "OK" : "FAIL") << "\n\n";
        };
        printRowState("ROW A", freshA);
        if (!sameRow(freshA, freshB)) printRowState("ROW B", freshB);

        std::vector<double> afterNetCosts;
        double afterCost = calcAllNetCosts(dd, p.useM1Aware, afterNetCosts);
        std::cout << "COST: before=" << initCost << "  after=" << afterCost
                  << "  delta=" << (afterCost - initCost > 0 ? "+" : "")
                  << (afterCost - initCost) << "\n\n";

        if (writeOA) {
            writeAllBackToOA(dd); design->save();
            std::cout << ">>> SAVED to OA (swapped state). View in Virtuoso.\n";
            std::cout << ">>> Press Enter to restore original...\n";
            std::cin.get();
        }

        restoreTransforms(dd, undo);
        bool allMatch = true;
        for (const auto& s : fullSave) {
            const auto& pi = dd.instances[s.idx];
            if (pi.x != s.x || pi.y != s.y || pi.orient != s.orient) {
                allMatch = false;
                std::cout << "  MISMATCH: inst[" << s.idx << "] (" << pi.name << ")\n";
            }
        }
        std::cout << "RESTORE: " << (allMatch ? "OK" : "FAIL") << "\n";

        std::vector<double> restoreNetCosts;
        double restoreCost = calcAllNetCosts(dd, p.useM1Aware, restoreNetCosts);
        bool costMatch = std::abs(restoreCost - initCost) < 0.001;
        std::cout << "COST after restore: " << restoreCost
                  << " (matches: " << (costMatch ? "OK" : "FAIL") << ")\n";

        if (writeOA) {
            writeAllBackToOA(dd); design->save();
            std::cout << ">>> SAVED to OA (restored). Design is back to normal.\n";
        }
    }
}

static void cmdTestHoriz(DesignData& dd, SAParams& p, oaDesign* design,
        MasterDesignCache& masterCache, bool writeOA) {
    FlatM1Context m1Ctx;
    if (p.useM1Aware) setupM1Aware(design, dd, p, masterCache, m1Ctx);

    std::vector<double> initNetCosts;
    double initCost = calcAllNetCosts(dd, p.useM1Aware, initNetCosts);
    oaCoord totalWidth = getTotalMovableWidth(dd);

    srandom(p.seed);
    std::cout << "=== TEST: performHorizontalMove (seed=" << p.seed << ") ===\n";
    std::cout << std::fixed << std::setprecision(3);
    std::cout << "Initial cost: " << initCost << "\n\n";

    std::vector<SavedTransform> fullSave;
    for (size_t i = 0; i < dd.instances.size(); i++)
        fullSave.push_back({static_cast<int>(i), dd.instances[i].x,
                            dd.instances[i].y, dd.instances[i].orient});

    srandom(p.seed);
    int pmi = random() % dd.numMovable;
    int pidx = dd.movableIndices[pmi];
    oaCoord step = p.poPitch > 0 ? p.poPitch : 1;
    int maxMult = std::max(1, static_cast<int>(totalWidth / step));
    int mult = (random() % maxMult) + 1;
    int dir = (random() % 2 == 0) ? -1 : 1;

    oaCoord bL, bB, bR, bT;
    getInstBbox(dd.instances[pidx], bL, bB, bR, bT);
    std::cout << "PICKED: inst[" << pidx << "] (" << dd.instances[pidx].name
              << ") in rowY=" << dd.rowY[pidx] << "\n";
    std::cout << "  shift = " << step << " x " << mult << " x " << dir
              << " = " << (step * mult * dir) << " DBU\n";
    std::cout << "BEFORE: origin=(" << dd.instances[pidx].x << ","
              << dd.instances[pidx].y << ") orient=" << dd.instances[pidx].orient
              << "  physLL=(" << bL << "," << bB << ")\n\n";

    srandom(p.seed);
    auto undo = performHorizontalMove(dd, p, totalWidth);
    getInstBbox(dd.instances[pidx], bL, bB, bR, bT);
    std::cout << "AFTER: origin=(" << dd.instances[pidx].x << ","
              << dd.instances[pidx].y << ") orient=" << dd.instances[pidx].orient
              << "  physLL=(" << bL << "," << bB << ")\n\n";

    oaCoord rowY = getInstRowY(dd.instances[pidx]);
    auto sorted = getInstancesInRowSorted(dd, rowY, dd.xCache);
    std::cout << "ROW " << rowY << " AFTER LEGALIZE (" << sorted.size() << " instances):\n";
    bool noOverlaps = true;
    oaCoord prev = 0; bool first = true;
    for (int sidx : sorted) {
        oaCoord l = dd.xCache[sidx].leftX, r = dd.xCache[sidx].rightX;
        oaCoord gap = first ? 0 : l - prev;
        if (!first && gap < -1) noOverlaps = false;
        std::cout << "  " << dd.instances[sidx].name
                  << "\tleftX=" << l << "\trightX=" << r
                  << (first ? "" : ("\tgap=" + std::to_string(gap))) << "\n";
        prev = r; first = false;
    }
    std::cout << "  No overlaps: " << (noOverlaps ? "OK" : "FAIL") << "\n\n";

    std::vector<double> afterNetCosts;
    double afterCost = calcAllNetCosts(dd, p.useM1Aware, afterNetCosts);
    std::cout << "COST: before=" << initCost << "  after=" << afterCost
              << "  delta=" << (afterCost - initCost > 0 ? "+" : "")
              << (afterCost - initCost) << "\n\n";

    if (writeOA) {
        writeAllBackToOA(dd); design->save();
        std::cout << ">>> SAVED to OA. Press Enter to restore...\n";
        std::cin.get();
    }

    restoreTransforms(dd, undo);
    bool allMatch = true;
    for (const auto& s : fullSave) {
        const auto& pi = dd.instances[s.idx];
        if (pi.x != s.x || pi.y != s.y || pi.orient != s.orient) allMatch = false;
    }
    std::cout << "RESTORE: " << (allMatch ? "OK" : "FAIL") << "\n";

    std::vector<double> restoreNetCosts;
    double restoreCost = calcAllNetCosts(dd, p.useM1Aware, restoreNetCosts);
    std::cout << "COST after restore: " << restoreCost
              << " (matches: " << (std::abs(restoreCost - initCost) < 0.001 ? "OK" : "FAIL") << ")\n";

    if (writeOA) {
        writeAllBackToOA(dd); design->save();
        std::cout << ">>> Restored and saved.\n";
    }
}

static void cmdTestVert(DesignData& dd, SAParams& p, oaDesign* design,
        MasterDesignCache& masterCache, bool writeOA) {
    FlatM1Context m1Ctx;
    if (p.useM1Aware) setupM1Aware(design, dd, p, masterCache, m1Ctx);

    std::vector<double> initNetCosts;
    double initCost = calcAllNetCosts(dd, p.useM1Aware, initNetCosts);

    srandom(p.seed);
    std::cout << "=== TEST: performVerticalMove (seed=" << p.seed << ") ===\n";
    std::cout << std::fixed << std::setprecision(3);
    std::cout << "Initial cost: " << initCost << "\n\n";

    std::vector<SavedTransform> fullSave;
    for (size_t i = 0; i < dd.instances.size(); i++)
        fullSave.push_back({static_cast<int>(i), dd.instances[i].x,
                            dd.instances[i].y, dd.instances[i].orient});

    srandom(p.seed);
    int pmi = random() % dd.numMovable;
    int pidx = dd.movableIndices[pmi];
    oaCoord origY = getInstRowY(dd.instances[pidx]);
    int pdir = (random() % 2 == 0) ? -1 : 1;
    int pmult = (random() % dd.numMovable) + 1;
    oaCoord pstep = p.yLego * pmult * pdir;

    std::cout << "PICKED: inst[" << pidx << "] (" << dd.instances[pidx].name
              << ") in rowY=" << dd.rowY[pidx] << "\n";
    std::cout << "  step = yLego(" << p.yLego << ") x " << pmult << " x " << pdir
              << " = " << pstep << " DBU\n";
    std::cout << "  targetY = " << origY << " + " << pstep << " = " << (origY + pstep) << "\n";

    oaCoord bL, bB, bR, bT;
    getInstBbox(dd.instances[pidx], bL, bB, bR, bT);
    std::cout << "BEFORE: origin=(" << dd.instances[pidx].x << ","
              << dd.instances[pidx].y << ") orient=" << dd.instances[pidx].orient
              << "  physBbox=(" << bL << "," << bB << "," << bR << "," << bT << ")\n\n";

    srandom(p.seed);
    auto undo = performVerticalMove(dd, p);

    if (undo.empty()) {
        std::cout << "VERTICAL MOVE REJECTED by constraint check\n";
    } else {
        getInstBbox(dd.instances[pidx], bL, bB, bR, bT);
        std::cout << "AFTER: origin=(" << dd.instances[pidx].x << ","
                  << dd.instances[pidx].y << ") orient=" << dd.instances[pidx].orient
                  << "  physBbox=(" << bL << "," << bB << "," << bR << "," << bT << ")\n\n";

        oaCoord newRowY = getInstRowY(dd.instances[pidx]);
        auto sorted = getInstancesInRowSortedAfterMove(dd, newRowY, undo, dd.xCache);
        std::cout << "TARGET ROW " << newRowY << " (" << sorted.size() << " instances):\n";
        bool noOverlaps = true;
        oaCoord prev = 0; bool first = true;
        for (int sidx : sorted) {
            oaCoord l = dd.xCache[sidx].leftX, r = dd.xCache[sidx].rightX;
            oaCoord gap = first ? 0 : l - prev;
            if (!first && gap < -1) noOverlaps = false;
            std::cout << "  " << dd.instances[sidx].name
                      << "\tleftX=" << l << "\trightX=" << r
                      << (first ? "" : ("\tgap=" + std::to_string(gap))) << "\n";
            prev = r; first = false;
        }
        std::cout << "  No overlaps: " << (noOverlaps ? "OK" : "FAIL") << "\n\n";

        std::vector<double> afterNetCosts;
        double afterCost = calcAllNetCosts(dd, p.useM1Aware, afterNetCosts);
        std::cout << "COST: before=" << initCost << "  after=" << afterCost
                  << "  delta=" << (afterCost - initCost > 0 ? "+" : "")
                  << (afterCost - initCost) << "\n\n";

        if (writeOA) {
            writeAllBackToOA(dd); design->save();
            std::cout << ">>> SAVED to OA. Press Enter to restore...\n";
            std::cin.get();
        }

        restoreTransforms(dd, undo);
        bool allMatch = true;
        for (const auto& s : fullSave) {
            const auto& inst = dd.instances[s.idx];
            if (inst.x != s.x || inst.y != s.y || inst.orient != s.orient) allMatch = false;
        }
        std::cout << "RESTORE: " << (allMatch ? "OK" : "FAIL") << "\n";

        std::vector<double> restoreNetCosts;
        double restoreCost = calcAllNetCosts(dd, p.useM1Aware, restoreNetCosts);
        std::cout << "COST after restore: " << restoreCost
                  << " (matches: " << (std::abs(restoreCost - initCost) < 0.001 ? "OK" : "FAIL") << ")\n";

        if (writeOA) {
            writeAllBackToOA(dd); design->save();
            std::cout << ">>> Restored and saved.\n";
        }
    }
}

static void cmdTestRowSwap(DesignData& dd, SAParams& p, oaDesign* design,
        MasterDesignCache& masterCache, bool writeOA) {
    FlatM1Context m1Ctx;
    if (p.useM1Aware) setupM1Aware(design, dd, p, masterCache, m1Ctx);

    std::vector<double> initNetCosts;
    double initCost = calcAllNetCosts(dd, p.useM1Aware, initNetCosts);

    srandom(p.seed);
    std::cout << "=== TEST: performRowSwapMove (seed=" << p.seed << ") ===\n";
    std::cout << std::fixed << std::setprecision(3);
    std::cout << "Initial cost: " << initCost << "\n\n";

    auto rows = getAllUniqueRowYs(dd);
    std::cout << "ROWS BEFORE (" << rows.size() << " rows):\n";
    for (oaCoord ry : rows) {
        auto insts = getInstancesInRow(dd, ry);
        std::cout << "  rowY=" << ry << "  instances=" << insts.size() << "\n";
    }
    std::cout << "\n";

    std::vector<SavedTransform> fullSave;
    for (size_t i = 0; i < dd.instances.size(); i++)
        fullSave.push_back({static_cast<int>(i), dd.instances[i].x,
                            dd.instances[i].y, dd.instances[i].orient});

    srandom(p.seed);
    int numRows = static_cast<int>(rows.size());
    int pri1 = random() % numRows, pri2 = random() % numRows;
    if (pri1 == pri2) pri2 = random() % numRows;
    std::cout << "PICKED: row[" << pri1 << "] (Y=" << rows[pri1]
              << ") <-> row[" << pri2 << "] (Y=" << rows[pri2] << ")\n";
    if (pri1 == pri2) std::cout << "  Same row — move will be skipped\n";
    std::cout << "\n";

    srandom(p.seed);
    auto undo = performRowSwapMove(dd);

    if (undo.empty()) {
        std::cout << "ROW SWAP SKIPPED (same row or not enough rows)\n";
    } else {
        for (const auto& u : undo)
            dd.rowY[u.idx] = getInstRowY(dd.instances[u.idx]);

        auto rowsAfter = getAllUniqueRowYs(dd);
        std::cout << "ROWS AFTER (" << rowsAfter.size() << " rows):\n";
        for (oaCoord ry : rowsAfter) {
            auto insts = getInstancesInRow(dd, ry);
            std::cout << "  rowY=" << ry << "  instances=" << insts.size() << " [";
            for (size_t j = 0; j < insts.size() && j < 5; j++) {
                if (j) std::cout << ", ";
                std::cout << dd.instances[insts[j]].name;
            }
            if (insts.size() > 5) std::cout << ", ...";
            std::cout << "]\n";
        }
        std::cout << "\n";

        std::vector<double> afterNetCosts;
        double afterCost = calcAllNetCosts(dd, p.useM1Aware, afterNetCosts);
        std::cout << "COST: before=" << initCost << "  after=" << afterCost
                  << "  delta=" << (afterCost - initCost > 0 ? "+" : "")
                  << (afterCost - initCost) << "\n\n";

        if (writeOA) {
            writeAllBackToOA(dd); design->save();
            std::cout << ">>> SAVED to OA. Press Enter to restore...\n";
            std::cin.get();
        }

        restoreTransforms(dd, undo);
        for (const auto& u : undo)
            dd.rowY[u.idx] = getInstRowY(dd.instances[u.idx]);

        bool allMatch = true;
        for (const auto& s : fullSave) {
            const auto& inst = dd.instances[s.idx];
            if (inst.x != s.x || inst.y != s.y || inst.orient != s.orient) allMatch = false;
        }
        std::cout << "RESTORE: " << (allMatch ? "OK" : "FAIL") << "\n";

        std::vector<double> restoreNetCosts;
        double restoreCost = calcAllNetCosts(dd, p.useM1Aware, restoreNetCosts);
        std::cout << "COST after restore: " << restoreCost
                  << " (matches: " << (std::abs(restoreCost - initCost) < 0.001 ? "OK" : "FAIL") << ")\n";

        if (writeOA) {
            writeAllBackToOA(dd); design->save();
            std::cout << ">>> Restored and saved.\n";
        }
    }
}

static void cmdTestLegalize(DesignData& dd, const SAParams& p,
        oaDesign* design, bool writeOA) {
    auto rows = getAllUniqueRowYs(dd);
    if (rows.empty()) { std::cerr << "No rows found\n"; return; }

    oaCoord testRowY = rows[0];
    oaCoord mpj = p.minPolyPitchMove * p.poPitch;
    std::cout << "=== TEST: legalizeRowCascade ===\n";
    std::cout << "rowY=" << testRowY << "  poPitch=" << p.poPitch
              << "  minPolyPitchMove=" << p.minPolyPitchMove
              << "  minPolyPitchJump=" << mpj << "\n\n";

    auto printRow = [&](const char* label, const std::vector<int>& sorted) {
        std::cout << label << ":\n";
        oaCoord prevRight = 0; bool first = true;
        for (int idx : sorted) {
            oaCoord l = dd.xCache.at(idx).leftX, r = dd.xCache.at(idx).rightX;
            oaCoord gap = first ? 0 : l - prevRight;
            std::string gapStr = first ? "---" :
                (gap < 0 ? "*** OVERLAP " + std::to_string(gap) + " ***" :
                 std::to_string(gap));
            bool aligned = (first || gap <= 1 || mpj == 0 ||
                            std::abs(gap - (gap / mpj) * mpj) <= 1);
            std::cout << "  " << dd.instances[idx].name
                      << "\tleftX=" << l << "\trightX=" << r
                      << "\tgap=" << gapStr
                      << ((!first && !aligned) ? "  (NOT aligned)" : "")
                      << "\n";
            prevRight = r; first = false;
        }
        std::cout << "\n";
    };

    auto sorted = getInstancesInRowSorted(dd, testRowY, dd.xCache);
    auto savedRow = saveRowTransforms(dd, testRowY);
    printRow("BEFORE (original)", sorted);

    int midIdx = sorted[sorted.size() / 2];
    dd.instances[midIdx].x -= 200;
    std::cout << ">>> Shifted " << dd.instances[midIdx].name << " left by 200 DBU\n\n";

    sorted = getInstancesInRowSorted(dd, testRowY, dd.xCache);
    printRow("AFTER SHIFT (with overlap)", sorted);

    if (writeOA) {
        writeAllBackToOA(dd); design->save();
        std::cout << ">>> SAVED to OA (overlap state). View in Virtuoso.\n";
        std::cout << ">>> Press Enter to continue to legalization...\n";
        std::cin.get();
    }

    legalizeRowCascade(dd, sorted, dd.xCache, p);
    sorted = getInstancesInRowSorted(dd, testRowY, dd.xCache);
    printRow("AFTER LEGALIZE", sorted);

    bool noOverlaps = true;
    for (size_t i = 1; i < sorted.size(); i++) {
        if (dd.xCache[sorted[i]].leftX < dd.xCache[sorted[i-1]].rightX - 1)
            noOverlaps = false;
    }
    std::cout << "No overlaps: " << (noOverlaps ? "OK" : "FAIL") << "\n";

    bool allAligned = true;
    for (size_t i = 1; i < sorted.size(); i++) {
        oaCoord gap = dd.xCache[sorted[i]].leftX - dd.xCache[sorted[i-1]].rightX;
        if (gap > 1 && mpj > 0) {
            oaCoord rem = gap - (gap / mpj) * mpj;
            if (std::abs(rem) > 1) allAligned = false;
        }
    }
    std::cout << "Gaps aligned to pitch: " << (allAligned ? "OK" : "FAIL") << "\n\n";

    if (writeOA) {
        writeAllBackToOA(dd); design->save();
        std::cout << ">>> SAVED to OA (legalized state). View in Virtuoso.\n";
        std::cout << ">>> Press Enter to restore original...\n";
        std::cin.get();
    }

    restoreTransforms(dd, savedRow);
    sorted = getInstancesInRowSorted(dd, testRowY, dd.xCache);
    printRow("AFTER RESTORE", sorted);

    bool allMatch = true;
    for (const auto& s : savedRow) {
        const auto& pi = dd.instances[s.idx];
        if (pi.x != s.x || pi.y != s.y || pi.orient != s.orient) allMatch = false;
    }
    std::cout << "Restore matches original: " << (allMatch ? "OK" : "FAIL") << "\n";

    if (writeOA) {
        writeAllBackToOA(dd); design->save();
        std::cout << ">>> SAVED to OA (restored original). Design is back to normal.\n";
    }
}

static void cmdDumpInstances(const DesignData& dd) {
    std::cout << "INSTANCES " << dd.instances.size() << "\n";
    for (int i = 0; i < static_cast<int>(dd.instances.size()); i++) {
        const auto& pi = dd.instances[i];
        oaCoord L, B, R, T;
        transformBoxInline(pi.masterBbox[0], pi.masterBbox[1],
                           pi.masterBbox[2], pi.masterBbox[3],
                           pi.x, pi.y, pi.orient, L, B, R, T);
        std::cout << i << "\t" << pi.name
                  << "\torigin=(" << pi.x << "," << pi.y << ")"
                  << "\torient=" << pi.orient
                  << "\tphys=(" << L << "," << B << "," << R << "," << T << ")"
                  << "\tconstraint=" << pi.constraintKey
                  << "\texcluded=" << pi.excluded << "\n";
    }
}

static void cmdDumpNets(const DesignData& dd) {
    std::cout << "NETS " << dd.nets.size() << "\n";
    for (size_t ni = 0; ni < dd.nets.size(); ni++) {
        std::cout << ni << "\t" << dd.nets[ni].name
                  << "\tpins=" << dd.nets[ni].pins.size() << "\n";
    }
}

static void cmdDumpPins(const DesignData& dd, const std::string& netName) {
    for (size_t ni = 0; ni < dd.nets.size(); ni++) {
        if (dd.nets[ni].name != netName) continue;
        std::cout << "NET " << dd.nets[ni].name
                  << "  pinFigs=" << dd.nets[ni].pins.size() << "\n";
        std::map<std::string, int> layerCount;
        for (const auto& pe : dd.nets[ni].pins)
            layerCount[pe.layer]++;
        std::cout << "Layer breakdown:";
        for (const auto& kv : layerCount)
            std::cout << "  " << kv.first << "=" << kv.second;
        std::cout << "\n";
        for (size_t pi = 0; pi < dd.nets[ni].pins.size(); pi++) {
            const auto& pe = dd.nets[ni].pins[pi];
            const auto& inst = dd.instances[pe.instIdx];
            oaCoord pL, pB, pR, pT;
            transformBoxInline(pe.pinBbox[0], pe.pinBbox[1],
                               pe.pinBbox[2], pe.pinBbox[3],
                               inst.x, inst.y, inst.orient, pL, pB, pR, pT);
            std::cout << "  pin[" << pi << "] inst=" << pe.instIdx
                      << " (" << inst.name << ")"
                      << "  layer=" << pe.layer
                      << "  masterBbox=(" << pe.pinBbox[0] << "," << pe.pinBbox[1]
                      << "," << pe.pinBbox[2] << "," << pe.pinBbox[3] << ")"
                      << "  absBbox=(" << pL << "," << pB << "," << pR << "," << pT << ")"
                      << "\n";
        }
        break;
    }
}

static void cmdDumpCost(DesignData& dd, const SAParams& p,
        oaDesign* design, MasterDesignCache& masterCache) {
    FlatM1Context m1Ctx;
    if (p.useM1Aware) {
        setupM1Aware(design, dd, p, masterCache, m1Ctx);
        std::cerr << "Flat M1: " << dd.flatM1.size() << " shapes\n";
    }

    std::vector<double> netCosts;
    double totalCost = calcAllNetCosts(dd, p.useM1Aware, netCosts);

    std::cout << std::fixed << std::setprecision(6);
    std::cout << "MODE " << (p.useM1Aware ? "M1-aware" : "simple-HPWL") << "\n";
    std::cout << "FIXED_IO_PINS " << dd.fixedIOPinCount
              << " on " << dd.fixedIOPins.size() << " nets\n";

    for (size_t ni = 0; ni < dd.nets.size(); ni++) {
        std::unordered_set<int> uniqueInsts;
        for (const auto& pe : dd.nets[ni].pins)
            uniqueInsts.insert(pe.instIdx);
        int nFixed = 0;
        auto it = dd.fixedIOPins.find(dd.nets[ni].name);
        if (it != dd.fixedIOPins.end()) nFixed = static_cast<int>(it->second.size());
        std::cout << ni << "\t" << dd.nets[ni].name
                  << "\tpinFigs=" << dd.nets[ni].pins.size()
                  << "\tinstTerms=" << uniqueInsts.size()
                  << "\tfixedIO=" << nFixed
                  << "\tcost=" << netCosts[ni] << "\n";
    }
    std::cout << "TOTAL_COST " << totalCost << "\n";
}

// ============================================================================
// Section 9: SA core loop (extracted from main)
// ============================================================================
struct SAResult {
    int accepted = 0, rejected = 0, improved = 0;
    int constraintRej = 0, boundaryRej = 0, metropolisRej = 0;
    double saTime = 0;
};

static SAResult runSALoop(DesignData& dd, SAParams& p, oaBlock* topBlock,
        FlatM1Context& m1Ctx, oaCoord totalWidth,
        int numIterations, int totalTempSteps) {
    SAResult sr;

    bool useBoundary = p.areaConstraint || p.hasBoundary
                       || p.targetWidthDBU > 0 || p.targetRows > 0;
    double areaCost = p.areaConstraint ? calcAreaCost(dd.boundary, dd.dbuPerUU) : 0.0;

    std::cerr << "\n=== Starting SA ===\n";
    std::cerr << std::fixed << std::setprecision(2);
    std::cerr << "Initial wire cost: " << dd.currentCost << "\n";

    int stepsWithoutImprovement = 0;
    int lastImprovedStep = 0;
    auto saStart = std::chrono::high_resolution_clock::now();

    double T = p.T_start;
    int currentTempStep = 0;
    while (T > p.T_end) {
        for (int iter = 0; iter < numIterations; iter++) {
            bool boundaryMode = (p.strictBoundary && p.hasBoundary)
                                || p.targetWidthDBU > 0 || p.targetRows > 0;
            int moveType;
            if (boundaryMode) {
                int r = random() % 100;
                if      (r < 55) moveType = 0;
                else if (r < 65) moveType = 1;
                else if (r < 85) moveType = 2;
                else             moveType = 3;
            } else {
                moveType = random() % 3;
            }

            std::vector<SavedTransform> undo;
            switch (moveType) {
                case 0: undo = performSwapMove(dd, p); if (!undo.empty()) dd.swapCount++; break;
                case 1: undo = performVerticalMove(dd, p); if (!undo.empty()) dd.vertCount++; break;
                case 2: undo = performHorizontalMove(dd, p, totalWidth); dd.horizCount++; break;
                case 3: undo = performRowSwapMove(dd); if (!undo.empty()) dd.rowSwapCount++; break;
            }

            if (undo.empty()) { sr.rejected++; sr.constraintRej++; continue; }

            std::vector<int> movedIdxs;
            movedIdxs.reserve(undo.size());
            for (const auto& u : undo) movedIdxs.push_back(u.idx);

            BoundaryState oldBoundary = dd.boundary;
            bool violated = false;
            if (useBoundary) {
                fastUpdateBoundary(dd.boundary, dd, movedIdxs);
                violated = checkBoundaryViolation(dd.boundary, p);
            }

            if (violated) {
                restoreTransforms(dd, undo);
                dd.boundary = oldBoundary;
                sr.rejected++; sr.boundaryRej++;
                continue;
            }

            DeltaResult dr = calcDeltaE(dd, p.useM1Aware, movedIdxs);
            double deltaArea = 0;
            if (p.areaConstraint) {
                double newArea = calcAreaCost(dd.boundary, dd.dbuPerUU);
                deltaArea = newArea - areaCost;
            }
            double deltaE = dr.delta + deltaArea;

            bool accept = (deltaE < 0)
                || ((random() % 1000000) / 1000000.0 < std::exp(-deltaE / T));

            if (accept) {
                sr.accepted++;
                dd.currentCost += deltaE;
                if (p.areaConstraint) areaCost += deltaArea;
                if (useBoundary) incrementalUpdateBoundary(dd.boundary, dd, movedIdxs);
                for (int idx : movedIdxs) dd.rowY[idx] = getInstRowY(dd.instances[idx]);
                if (p.useM1Aware) rebuildFlatM1FromArrays(dd, topBlock, m1Ctx);

                if (dd.currentCost < dd.bestCost) {
                    dd.bestCost = dd.currentCost;
                    snapshotBest(dd);
                    dd.bestNetCosts = dd.netCosts;
                    sr.improved++;
                    lastImprovedStep = currentTempStep;
                    double bestWire = 0;
                    for (double c : dd.netCosts) bestWire += c;
                    const char* moveNames[] = {"Swap", "Vertical", "Horizontal", "Row Swap"};
                    std::cerr << " Temp=" << std::fixed << std::setprecision(3) << T
                              << ": New Best | Wire Length: "
                              << std::setprecision(2) << bestWire << "um (Cost) ("
                              << moveNames[moveType] << ")\n";
                }
            } else {
                restoreTransforms(dd, undo);
                rollbackNetCosts(dd, dr);
                dd.boundary = oldBoundary;
                sr.rejected++; sr.metropolisRej++;
            }
        }

        T *= p.alpha;
        currentTempStep++;

        stepsWithoutImprovement = currentTempStep - lastImprovedStep;
        if (T < 1.0 && stepsWithoutImprovement >= 5) {
            std::cerr << "\n*** Early stop: no improvement for "
                      << stepsWithoutImprovement << " steps (T="
                      << std::setprecision(4) << T << " < 1.0) ***\n";
            break;
        }

        if (!p.configFile.empty()) {
            auto now = std::chrono::high_resolution_clock::now();
            double elapsed = std::chrono::duration<double>(now - saStart).count();
            double avgStep = elapsed / std::max(1, currentTempStep);
            int remaining = totalTempSteps - currentTempStep;
            double eta = avgStep * remaining;

            std::cerr << "[STEP] " << currentTempStep << " " << totalTempSteps
                      << " " << std::fixed << std::setprecision(1) << elapsed
                      << " " << std::setprecision(1) << eta << "\n";
            std::cerr.flush();

            std::string stopFile = p.configFile + ".stop";
            std::ifstream sf(stopFile);
            if (sf.is_open()) {
                sf.close();
                std::remove(stopFile.c_str());
                std::cerr << "\n*** Cancelled by user (stop file detected) ***\n";
                break;
            }
        }
    }

    auto saEnd = std::chrono::high_resolution_clock::now();
    sr.saTime = std::chrono::duration<double>(saEnd - saStart).count();
    int mins = static_cast<int>(sr.saTime) / 60;
    int secs = static_cast<int>(sr.saTime) % 60;

    std::cerr << std::fixed << std::setprecision(2);
    std::cerr << "\n--- SA Finished ---\n";
    std::cerr << "Move Statistics:\n";
    std::cerr << "  Swaps: " << dd.swapCount << "\n";
    std::cerr << "  Vertical Moves: " << dd.vertCount << "\n";
    std::cerr << "  Horizontal Moves: " << dd.horizCount << "\n";
    if (dd.rowSwapCount > 0)
        std::cerr << "  Row Swaps: " << dd.rowSwapCount << "\n";
    std::cerr << "  Accepted: " << sr.accepted << "  Rejected: " << sr.rejected
              << "  Improved: " << sr.improved << "\n";
    std::cerr << "  Reject breakdown: constraint=" << sr.constraintRej
              << "  boundary=" << sr.boundaryRej
              << "  metropolis=" << sr.metropolisRej << "\n";
    if (mins > 0)
        std::cerr << "  Time: " << mins << ":" << std::setfill('0')
                  << std::setw(2) << secs << " min\n";
    else
        std::cerr << "  Time: " << secs << " sec\n";

    // Restore best placement
    for (size_t i = 0; i < dd.instances.size(); i++) {
        dd.instances[i].x      = dd.bestPlacement[i].x;
        dd.instances[i].y      = dd.bestPlacement[i].y;
        dd.instances[i].orient = dd.bestPlacement[i].orient;
    }
    if (p.useM1Aware) rebuildFlatM1FromArrays(dd, topBlock, m1Ctx);

    return sr;
}

// ============================================================================
// Section 9b: Post-SA alignment to PRBoundary
// ============================================================================
static void postSAFinalize(DesignData& dd, const SAParams& p,
        oaBlock* topBlock, FlatM1Context& m1Ctx) {
    if (!p.hasBoundary || p.skipPostSAAlign) return;

    buildRowMap(dd);
    initBoundary(dd.boundary, dd);

    oaCoord shiftX = p.bndLLX - dd.boundary.minX;
    oaCoord shiftY = p.bndLLY - dd.boundary.minY;

    if (shiftX != 0 || shiftY != 0) {
        std::cerr << "Post-SA alignment: shifting placement by ("
                  << shiftX << "," << shiftY << ") to align with PRBoundary ("
                  << p.bndLLX << "," << p.bndLLY << ")\n";
        for (size_t i = 0; i < dd.instances.size(); i++) {
            dd.instances[i].x += shiftX;
            dd.instances[i].y += shiftY;
        }
        initBoundary(dd.boundary, dd);
        oaCoord placementW = dd.boundary.maxX - dd.boundary.minX;
        oaCoord placementH = dd.boundary.maxY - dd.boundary.minY;
        oaCoord boundaryW = p.bndURX - p.bndLLX;
        oaCoord boundaryH = p.bndURY - p.bndLLY;
        if (placementW <= boundaryW && placementH <= boundaryH) {
            std::cerr << "  Placement fits in PRBoundary: OK ("
                      << placementW << "x" << placementH << " <= "
                      << boundaryW << "x" << boundaryH << ")\n";
        } else {
            std::cerr << "  WARNING: Placement exceeds PRBoundary ("
                      << placementW << "x" << placementH << " vs "
                      << boundaryW << "x" << boundaryH << ")\n";
        }
        if (p.useM1Aware) rebuildFlatM1FromArrays(dd, topBlock, m1Ctx);
    }
}

// ============================================================================
// Section 9c: Write SA results to JSON and OA
// ============================================================================
static void writeSAResults(DesignData& dd, const SAParams& p,
        const SAResult& sr, double finalCost,
        const std::vector<double>& finalNetCosts,
        oaDesign* design, bool writeOA) {
    if (!p.resultsFile.empty()) {
        auto round3 = [](double v) { return std::round(v * 1000.0) / 1000.0; };
        int tH = static_cast<int>(sr.saTime) / 3600;
        int tM = (static_cast<int>(sr.saTime) % 3600) / 60;
        int tS = static_cast<int>(sr.saTime) % 60;
        char timeBuf[32];
        std::snprintf(timeBuf, sizeof(timeBuf), "%02d:%02d:%02d", tH, tM, tS);

        Json::Value rj;
        rj["bestCost"] = round3(finalCost);
        Json::Value ms;
        ms["swap"] = dd.swapCount;         ms["vertical"] = dd.vertCount;
        ms["horizontal"] = dd.horizCount;  ms["rowSwap"] = dd.rowSwapCount;
        ms["accepted"] = sr.accepted;      ms["rejected"] = sr.rejected;
        ms["improved"] = sr.improved;
        ms["constraintRej"] = sr.constraintRej;
        ms["boundaryRej"] = sr.boundaryRej;
        ms["metropolisRej"] = sr.metropolisRej;
        ms["time"] = std::string(timeBuf);
        rj["moveStats"] = ms;
        Json::Value placements(Json::arrayValue);
        for (size_t i = 0; i < dd.instances.size(); i++) {
            Json::Value pl;
            pl["name"] = dd.instances[i].name;
            pl["x"] = dd.instances[i].x;
            pl["y"] = dd.instances[i].y;
            pl["orient"] = static_cast<int>(dd.instances[i].orient);
            placements.append(pl);
        }
        rj["bestPlacement"] = placements;
        Json::Value costs;
        for (size_t i = 0; i < dd.nets.size(); i++)
            costs[dd.nets[i].name] = round3(finalNetCosts[i]);
        rj["netCosts"] = costs;
        std::ofstream rf(p.resultsFile);
        if (rf.is_open()) {
            Json::StreamWriterBuilder wb;
            wb["indentation"] = "  ";
            rf << Json::writeString(wb, rj) << "\n";
            std::cerr << "Results written to: " << p.resultsFile << "\n";
        } else {
            std::cerr << "WARNING: Cannot write results to " << p.resultsFile << "\n";
        }
    }

    if (writeOA) {
        writeAllBackToOA(dd);
        design->save();
    }
}

int main(int argc, char* argv[]) {
    if (argc < 2) {
        std::cerr << "Usage: " << argv[0]
                  << " --config <json_file>\n"
                  << "   or: " << argv[0]
                  << " <cds.lib> <lib> <cell> <view> [options]\n";
        return 1;
    }

    SAParams p;
    bool dumpInstances = false, dumpNets = false, dumpCost = false, dumpRows = false;
    bool testFlip = false, testLegalize = false, testSwap = false, testHoriz = false, testVert = false, testRowSwap = false;
    bool writeOA = false;
    std::string dumpPinsNet;
    std::string cdsLibPath, libName, cellName, viewName;
    bool configMode = false;

    // Check for --config mode
    for (int i = 1; i < argc; i++) {
        if (std::string(argv[i]) == "--config" && i+1 < argc) {
            configMode = true;
            p.configFile = argv[++i];
            break;
        }
    }

    if (configMode) {
        if (!parseJsonConfig(p.configFile, p, cdsLibPath, libName, cellName, viewName, writeOA)) return 1;
    } else {
        if (argc < 5) {
            std::cerr << "Usage: " << argv[0] << " <cds.lib> <lib> <cell> <view> [options]\n";
            return 1;
        }
        cdsLibPath = argv[1]; libName = argv[2]; cellName = argv[3]; viewName = argv[4];
    }

    // Parse CLI flags (works in both config and legacy mode, CLI overrides config)
    for (int i = (configMode ? 1 : 5); i < argc; i++) {
        std::string arg(argv[i]);
        if (arg == "--config" && i+1 < argc) { ++i; continue; }
        if      (arg == "--dump-instances")    dumpInstances = true;
        else if (arg == "--dump-nets")         dumpNets = true;
        else if (arg == "--dump-cost")         dumpCost = true;
        else if (arg == "--dump-rows")         dumpRows = true;
        else if (arg == "--dump-pins" && i+1 < argc) dumpPinsNet = argv[++i];
        else if (arg == "--test-flip")         testFlip = true;
        else if (arg == "--test-legalize")     testLegalize = true;
        else if (arg == "--test-swap")         testSwap = true;
        else if (arg == "--test-horiz")        testHoriz = true;
        else if (arg == "--test-vert")         testVert = true;
        else if (arg == "--test-rowswap")     testRowSwap = true;
        else if (arg == "--write-oa")          writeOA = true;
        else if (arg == "--m1-aware")          p.useM1Aware = true;
        else if (arg == "--T-start"   && i+1 < argc) p.T_start = std::stod(argv[++i]);
        else if (arg == "--T-end"     && i+1 < argc) p.T_end   = std::stod(argv[++i]);
        else if (arg == "--alpha"     && i+1 < argc) p.alpha   = std::stod(argv[++i]);
        else if (arg == "--iter-per-inst" && i+1 < argc) p.iterPerInst = std::stoi(argv[++i]);
        else if (arg == "--po-pitch"  && i+1 < argc) p.poPitch = std::stoi(argv[++i]);
        else if (arg == "--y-lego"    && i+1 < argc) p.yLego   = std::stoi(argv[++i]);
        else if (arg == "--min-poly-pitch-move" && i+1 < argc) p.minPolyPitchMove = std::stoi(argv[++i]);
        else if (arg == "--seed"      && i+1 < argc) p.seed    = std::stoi(argv[++i]);
        else if (arg == "--strict-boundary")   p.strictBoundary = true;
        else if (arg == "--no-strict-boundary") p.forceNoStrict = true;
        else if (arg == "--area-constraint")   p.areaConstraint = true;
        else if (arg == "--target-width" && i+1 < argc) p.targetWidthDBU = std::stoi(argv[++i]);
        else if (arg == "--target-rows"  && i+1 < argc) p.targetRows = std::stoi(argv[++i]);
        else if (arg == "--constraint-file" && i+1 < argc) p.constraintFile = argv[++i];
        else if (arg == "--exclude-file"    && i+1 < argc) p.excludeFile = argv[++i];
        else if (arg == "--boundary" && i+1 < argc) {
            p.hasBoundary = true;
            std::string bnd(argv[++i]);
            for (char& c : bnd) if (c == ',') c = ' ';
            std::istringstream bs(bnd);
            bs >> p.bndLLX >> p.bndLLY >> p.bndURX >> p.bndURY;
        }
    }

    std::vector<oaLib*> libs;
    try {
        oaDesignInit();
        openLibraries(cdsLibPath, libs);
        if (libs.empty()) { std::cerr << "No libraries opened\n"; return 1; }

        // Upgrade target library to write access if --write-oa
        if (writeOA) {
            oaNativeNS oaNS;
            oaScalarName oaLibName(oaNS, libName.c_str());
            oaLib* targetLib = oaLib::find(oaLibName);
            if (targetLib) {
                targetLib->releaseAccess();
                targetLib->getAccess(oacWriteLibAccess, 600);
                std::cerr << "Upgraded library " << libName << " to WRITE access\n";
            }
        }

        oaDesign* design = nullptr;
        if (writeOA) {
            oaNativeNS oaNS;
            oaScalarName oaLibName(oaNS, libName.c_str());
            oaScalarName oaCellName(oaNS, cellName.c_str());
            oaScalarName oaViewName(oaNS, viewName.c_str());
            if (oaDesign::exists(oaLibName, oaCellName, oaViewName))
                design = oaDesign::open(oaLibName, oaCellName, oaViewName, 'a');
            std::cerr << "Opened design in WRITE mode\n";
        } else {
            design = openDesign(libName, cellName, viewName);
        }
        if (!design) {
            std::cerr << "Cannot open design\n";
            for (auto* l : libs) l->close();
            return 1;
        }

        MasterDesignCache masterCache;
        DesignData dd;
        if (!extractDesignData(design, masterCache, p, dd)) {
            std::cerr << "Failed to extract design data\n";
            design->close(); for (auto* l : libs) l->close();
            return 1;
        }

        // Extract fixed I/O pins (top-level ports)
        // Use JSON-provided pin metals so ports on m3/m4/etc are found
        std::unordered_set<std::string> pinMetalsSet = kPinMetalLayerNames;
        if (!p.jsonPinMetals.empty()) {
            pinMetalsSet.clear();
            for (const auto& m : p.jsonPinMetals) pinMetalsSet.insert(m);
        }
        const auto& powerNetsSet = p.jsonPowerNets.empty() ? kPowerNetNames : p.jsonPowerNets;
        extractFixedIOPins(design, dd, pinMetalsSet, powerNetsSet);

        // When boundary is active, filter fixed pins: keep only those fully inside
        if (p.hasBoundary && dd.fixedIOPinCount > 0) {
            int keptCount = 0, droppedCount = 0;
            for (auto& kv : dd.fixedIOPins) {
                std::vector<FixedIOPin> kept;
                for (const auto& fp : kv.second) {
                    bool inside = fp.llx >= p.bndLLX && fp.urx <= p.bndURX
                               && fp.lly >= p.bndLLY && fp.ury <= p.bndURY;
                    if (inside) { kept.push_back(fp); keptCount++; }
                    else droppedCount++;
                }
                kv.second = std::move(kept);
            }
            for (auto it = dd.fixedIOPins.begin(); it != dd.fixedIOPins.end(); ) {
                if (it->second.empty()) it = dd.fixedIOPins.erase(it);
                else ++it;
            }
            dd.fixedIOPinCount = keptCount;
            if (droppedCount > 0)
                std::cerr << "Fixed pins: kept " << keptCount << " inside boundary, dropped "
                          << droppedCount << " outside/overlapping\n";
            if (keptCount > 0) {
                if (p.forceNoStrict) {
                    std::cerr << "Fixed pins inside boundary detected, but --no-strict-boundary overrides\n";
                } else {
                    if (!p.strictBoundary)
                        std::cerr << "Fixed pins inside boundary detected: enabling strict boundary\n";
                    p.strictBoundary = true;
                    p.skipPostSAAlign = true;
                }
            }
        }

        // Build fixed IO pin index for fast lookup (integer instead of string hash)
        for (size_t ni = 0; ni < dd.nets.size(); ni++) {
            auto it = dd.fixedIOPins.find(dd.nets[ni].name);
            if (it != dd.fixedIOPins.end() && !it->second.empty()) {
                dd.nets[ni].fixedIOIdx = static_cast<int>(dd.fixedIOPinsByIdx.size());
                dd.fixedIOPinsByIdx.push_back(it->second);
            }
        }

        // g_pinBboxBuf is not thread-safe — default to single thread,
        // SA loop overrides with auto-selected count later
        omp_set_num_threads(1);

        // Build row map and boundary (needed by moves and SA loop)
        buildRowMap(dd);
        initBoundary(dd.boundary, dd);

        // Auto-detect yLego if not provided
        if (p.yLego <= 0) {
            p.yLego = autoDetectYLego(dd);
            if (p.yLego > 0)
                std::cerr << "yLego auto-detected: " << p.yLego << " DBU\n";
        }

        oaCoord totalWidth = getTotalMovableWidth(dd);

        // Auto-calculate alpha if not provided (matches SKILL nvMclickAlibCalculateTemperatureAlpha)
        if (p.alpha <= 0.0) {
            int qualityLevel = std::max(1, p.iterPerInst / 100);
            double minSteps = 21.0, maxSteps = 31.0;
            double desiredSteps = minSteps + ((double(qualityLevel) - 1.0) / 9.0) * (maxSteps - minSteps);
            p.alpha = std::exp(std::log(p.T_end / p.T_start) / desiredSteps);
            std::cerr << "Alpha auto-calculated: " << std::setprecision(6) << p.alpha
                      << "  (quality=" << qualityLevel
                      << ", desiredSteps=" << desiredSteps << ")\n";
        }

        int numIterations = p.iterPerInst * dd.numMovable;
        int totalTempSteps = std::max(1, static_cast<int>(
            std::ceil(std::log(p.T_end / p.T_start) / std::log(p.alpha))));

        std::cerr << "Rows: " << getAllUniqueRowYs(dd).size()
                  << "  Boundary: (" << dd.boundary.minX << "," << dd.boundary.minY
                  << ") to (" << dd.boundary.maxX << "," << dd.boundary.maxY << ")"
                  << "  totalWidth=" << totalWidth
                  << "  yLego=" << p.yLego << "\n";
        std::cerr << "SA params: T_start=" << p.T_start << "  T_end=" << p.T_end
                  << "  alpha=" << p.alpha << "  iterPerInst=" << p.iterPerInst
                  << "  numIterations=" << numIterations
                  << "  totalTempSteps=" << totalTempSteps
                  << "  seed=" << p.seed << "\n";
        std::cerr << "Boundary: strict=" << (p.strictBoundary ? "true" : "false")
                  << "  skipPostSAAlign=" << (p.skipPostSAAlign ? "true" : "false") << "\n";

        // ==============================================================
        // Test/dump commands (each exits after running)
        // ==============================================================
        bool handled = false;
        if (dumpRows)           { cmdDumpRows(dd, p); handled = true; }
        else if (testFlip)      { cmdTestFlip(dd, p); handled = true; }
        else if (testSwap)      { cmdTestSwap(dd, p, design, masterCache, writeOA); handled = true; }
        else if (testHoriz)     { cmdTestHoriz(dd, p, design, masterCache, writeOA); handled = true; }
        else if (testVert)      { cmdTestVert(dd, p, design, masterCache, writeOA); handled = true; }
        else if (testRowSwap)   { cmdTestRowSwap(dd, p, design, masterCache, writeOA); handled = true; }
        else if (testLegalize)  { cmdTestLegalize(dd, p, design, writeOA); handled = true; }
        else if (dumpInstances) { cmdDumpInstances(dd); handled = true; }
        else if (dumpNets)      { cmdDumpNets(dd); handled = true; }
        else if (!dumpPinsNet.empty()) { cmdDumpPins(dd, dumpPinsNet); handled = true; }
        else if (dumpCost)      { cmdDumpCost(dd, p, design, masterCache); handled = true; }

        if (handled) {
            closeAll(design, masterCache, libs);
            return 0;
        }

        // ==============================================================
        // SA LOOP
        // ==============================================================
        {
            FlatM1Context m1Ctx;
            oaBlock* topBlock = design->getTopBlock();
            if (p.useM1Aware) {
                setupM1Aware(design, dd, p, masterCache, m1Ctx);
                std::cerr << "Flat M1: " << dd.flatM1.size() << " shapes\n";
            }

            // Auto-select thread count based on design size
            {
                int numThreads;
                int nNets = static_cast<int>(dd.nets.size());
                if (nNets < 200)       numThreads = 1;
                else if (nNets < 500)  numThreads = 4;
                else if (nNets < 1000) numThreads = 8;
                else                   numThreads = 16;
                omp_set_num_threads(numThreads);
                std::cerr << "Threads: " << numThreads
                          << " (auto, based on " << nNets << " nets)\n";
            }

            // Initialize RNG
            if (p.seed == 0)
                p.seed = static_cast<int>(time(nullptr));
            srandom(p.seed);
            std::cerr << "Seed: " << p.seed
                      << (p.seed == static_cast<int>(time(nullptr)) ? " (random)" : " (user)") << "\n";

            // Compute initial cost
            double wireCost = calcAllNetCosts(dd, p.useM1Aware, dd.netCosts);
            double areaCost = p.areaConstraint ? calcAreaCost(dd.boundary, dd.dbuPerUU) : 0.0;
            dd.currentCost = wireCost + areaCost;
            dd.bestCost = dd.currentCost;
            dd.bestNetCosts = dd.netCosts;
            snapshotBest(dd);

            // Run SA
            SAResult sr = runSALoop(dd, p, topBlock, m1Ctx, totalWidth,
                                    numIterations, totalTempSteps);

            // Post-SA alignment
            postSAFinalize(dd, p, topBlock, m1Ctx);

            // Final cost and results
            std::vector<double> finalNetCosts;
            double finalCost = calcAllNetCosts(dd, p.useM1Aware, finalNetCosts);
            writeSAResults(dd, p, sr, finalCost, finalNetCosts, design, writeOA);
        }

        closeAll(design, masterCache, libs);
        return 0;

    } catch (oaException& ex) {
        std::cerr << "OA exception: " << ex.getMsg() << "\n";
        for (auto* l : libs) { try { l->close(); } catch (...) {} }
        return 1;
    }
}
