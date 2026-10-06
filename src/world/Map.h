// Map.h — 地图网格 + BMP 解析 + 首都放置 + 城市注册表（翻新计划 §2.1 / §3.1 world/）。
// 语义必须与原版 mmap 完全一致（含屏幕朝向：世界 y=0 在屏幕底，见翻新计划 §2.1）。
// P13（思路 9.1）：城市从单格 bool 改为多格基建地块 + 全局注册表（cityId），等级幂律采样。
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "core/Config.h"
#include "core/Random.h"
#include "world/MapDefinition.h"
#include "world/tiling/Tiling.h"

namespace lw {

class Snapshot;  // replay/Snapshot.h：读档需重建网格/首都/城市（Phase 6）

// 城市（P13 多格重构）：注册表存于 Map，cityId = 注册表下标，全图唯一、永不回收
// （城市一经放置整局存在，仅易主不销毁 → 下标稳定，无需空闲列表）。
// P12：基建格集合由 锚点格（baseIndex）+ 形状（level 查 cfg.city.setFor(tiling)）隐式导出
// （形状 = 相对锚格中心的世界单位 U 偏移集，见 Config::City::Shape），取代矩形 (baseX, baseY, w, h)。
struct City {
    int id = -1;               // cityId（Map 注册表下标）
    int ownerId = 0;           // 归属势力 id（0 = 中立/未占）
    double level = 1.0;        // 等级（当前严格等于城市基建区域面积，单位 U²）
    double area = 1.0;         // 城市基建区域面积（单位 U²；当前 area == level）
    int baseX = 0, baseY = 0;  // 锚点坐标（方：(x,y)；六/三：(c,r)；快照序列化）
    int baseIndex = -1;        // 锚点格下标（P12；快照序列化）
    int shapeVariant = 0;      // 形状表变体下标（同级多形状时放置选定，快照序列化；
                               // 渲染/读档用同一变体保证形状一致；旧档默认 0）。
    // 显示用 AABB 尺寸：方形是离散格数；非方形由世界坐标跨度四舍五入得到，仅供指示器布局。
    int w = 1, h = 1;
    int lastProduceArmyN = 0;  // 产兵计数（保留原语义；公平调度 least-recent 排序键）
    std::uint64_t lastCapturedTick = 0;  // 最近一次整城易主/建立 tick（P15 首都"最久未被攻破"）
    double centerX_ = 0, centerY_ = 0;   // 形状几何中心（世界坐标；产兵/玩家指示锚点）
    double centerX() const { return centerX_; }
    double centerY() const { return centerY_; }
};

// 建筑（建筑系统规格 §2）：一格一个，**不是 ECS 实体**（带 Collider 会被当成兵，
// 快照实体格式也只支持兵/子弹/特效）。唯一权威存储 = Map 的 buildings_ 注册表 +
// MapCell::buildingId 反查；id 与 cityId 同策略：**不回收**（索引稳定、快照简单）。
struct Building {
    int id = -1;            // 注册表下标（buildingId）
    BuildingType type = BuildingType::turret;
    int ownerId = 0;        // 归属势力 id
    int cellIndex = -1;     // 所在地图格下标
    double facingRad = 0.0; // 朝向（仅炮塔/转向塔有意义；无方向建筑恒 0）
    // 周期动作计数（炮塔射速；语义同 comp::Behavior::counter：每次周期阶段自增，到周期发射后归零）。
    // 存注册表里 → 随快照的 buildings 段自动往返，无需额外实体/字段。
    int actionCounter = 0;
};

// 单个网格单元（原版 Map 类）。
struct MapCell {
    int belongi = 0;    // 归属势力 id，0 = 中立
    bool land = false;  // false = 海, true = 陆
    bool mountain = false;  // 山（P5；陆地子集：land=true 且 mountain=true）
    // 可产城格（P5 改版）：陆地且源 g>probFloor（基图允许该格成为城市，即 ramp(g)>0）。
    // Set while a definition is loaded; used by capital placement only.
    bool cityAllowed = false;
    // P13：所属城市 id（Map 注册表下标）；-1 = 非城市基建地块。取代旧 bool city。
    int cityId = -1;
    // 建筑系统：该格建筑 id（Map 注册表下标）；-1 = 无建筑。与 buildings_ 双簿记，
    // 不变量 buildingAt(b.cellIndex) == b.id（addBuilding 加 assert）。
    int buildingId = -1;
};

// 通用边要素位掩码（河流系统 §5.2/R9）：河是第一个使用者；铁路/城墙/桥/防线可加位。
// 河是**边**属性，不是格属性（MapCell 不加字段）。
enum class EdgeFeature : std::uint8_t {
    River = 1u << 0,
};

class Map {
    friend class Snapshot;  // 读档直接重建 cells_/capitals_/cities_（Phase 6）

public:
    Map() = default;

    // 从配置拷贝尺寸，并预分配网格（全海）。
    void configure(const Config::Map& cfg);
    // Configure from already canonical native dimensions (no user-dimension
    // normalization).
    void configureCanonical(TilingType tiling, int cols, int rows);
    // 地形基图参数（P5 改版）：海陆阈值 + 概率 ramp + 移动规则（默认值即 Config::Terrain 默认）。
    void setTerrain(const Config::Terrain& t) { terrain_ = t; }
    const Config::Terrain& terrain() const { return terrain_; }
    // P13：城市等级形状表（默认值即 Config::City 内置表）。
    void setCityConfig(const Config::City& c) { cityConfig_ = c; }
    const Config::City& cityConfig() const { return cityConfig_; }

    // 方案 A：按原版逐字节解析 24bit BMP（54 字节头 + 每行 width*3+1 填充 + BGR + 自底向上）。
    // 地形基图编码（P5 改版）：任一分量 < terrain.seaChannelMin → 海（不掷骰）；
    // 否则 → 陆。**两遍读取**（P13）：第一遍读全图通道确定海/陆并**置全图 cell.land**
    //（确定性，不掷骰）——必须先行，否则第二遍放置多格形状时要检查的"未来格"（同行右侧/
    // 下方行）land 仍是 clear 默认 false，放置恒失败（2026-08-07 修，多格城全部塌缩为 1 级）；
    // 第二遍按原迭代序（y 先行后列）逐格掷山/城骰并放置城市形状。
    // 每陆格掷山骰一次（恒）；城概率仅在未被既有城市形状占用的格上掷（占用格跳过，
    // 不掷城概率，RNG 位置确定性）；城概率通过 → 先采样等级、再尝试放置，失败回退 1 级。
    // ramp(x) = clamp((x - probFloor) / probScale, 0, 1)。海/陆确定性、山/城概率性（种子相关）。
    // 失败返回 false。
    bool loadFromDefinition(const MapDefinition& definition, std::string* err = nullptr);
    bool loadFromLandmap(const std::string& path, std::string* err = nullptr);
    // P12：lwmap 加载（六/三角地形基图；自描述格式，见 MapGenerator）。通道语义与 BMP
    // 周期块坐标 (c, r) → 基础格 0 的下标。
    int cellIndexAt(int c, int r) const;
    // 带周期块基础格序号的版本。
    int cellIndexAt(int c, int r, int b) const;

    // 邻海修正（P5/P4）：方形山格 8 邻域、其它密铺共享顶点的点邻有海格 → 置普通陆。
    // 纯循环、无 RNG、确定性。
    void correctMountainCoast();

    // 放置 factionCount 个首都：全 17 密铺统一算法（方/六/三与半正/Laves 无分支）。
    // 候选 = **已有城市**（不再"空位新塞 1 级城"），按城市 id 升序，与势力列表无关。
    // 选位 = 分层均匀：按地图长宽比切 cols×rows ≥ factionCount 个格子，层心加随机抖动
    //（每局不同的主来源），每层取"离层心最近且离已选首都 ≥ capitalMinDistance"的城；
    // 名额不足按"离已选首都最远"补齐，再做 2 轮交换改良。间距是目标而非硬保证。
    // 城市数 < factionCount 时告警且返回 false（不伪造城市）；详见 .docs/首都落位方案.md。
    bool placeCapitals(Rng& rng, int factionCount = kPlayerFactionCount);


    // P12：按格下标取格（平铺数组下标，见 Tiling.h 头注；全密铺统一用）。
    MapCell& atIndex(int idx);
    const MapCell& atIndex(int idx) const;
    // P12：密铺几何（世界范围/中心/取格/邻接/穿越）。
    TilingType tiling() const { return geom_.type; }
    const TilingGeom& geom() const { return geom_; }
    double worldWidth() const { return geom_.worldWidth(); }
    double worldHeight() const { return geom_.worldHeight(); }
    int cellCount() const { return geom_.cellCount(); }
    void cellCenter(int idx, double& wx, double& wy) const { geom_.cellCenter(idx, wx, wy); }

    int width() const { return width_; }
    int height() const { return height_; }
    // 全图城市实体数（P13：注册表大小；旧语义为格子数，现已重构）。
    int totalCities() const { return static_cast<int>(cities_.size()); }
    int capitalX(int index) const { return capitalX_[static_cast<size_t>(index)]; }
    int capitalY(int index) const { return capitalY_[static_cast<size_t>(index)]; }
    // 首都所在周期块的基础格 b。
    int capitalB(int index) const { return capitalB_[static_cast<size_t>(index)]; }
    int capitalCount() const { return static_cast<int>(capitalX_.size()); }

    // ---- 城市注册表（P13/P12）----
    // 等级采样（幂律，思路 9.1）：s = alpha + beta，P(L=1)=1-2^-s; P(L=2)=2^-s-4^-s; ...
    // u = rng.unit()（1 次 RNG）按累计概率定等级。纯函数，公开以便单测各分支。
    // set = 该密铺的等级集（cfg.city.setFor(tiling)）。
    static double sampleCityLevel(const Config::City& cc, const Config::City::TilingSet& set,
                                  Rng& rng);
    int cityCount() const { return static_cast<int>(cities_.size()); }
    const std::vector<City>& cities() const { return cities_; }
    const City& city(int id) const { return cities_[static_cast<size_t>(id)]; }
    City& city(int id) { return cities_[static_cast<size_t>(id)]; }
    // P12：城市基建格下标集合（形状 = 锚点 + level 查密铺形状表，经 U 偏移解析）。
    std::vector<int> cityCells(const City& c) const;
    // P12：形状 → 基建格下标（level + 锚点格 index + 变体 variant；界外格 = -1）。
    // 公开供放置/渲染/测试。
    std::vector<int> shapeCells(double level, int anchorIndex, int variant) const;
    // P12：城市形状几何中心（世界坐标；= 全部基建格中心平均；方 = baseX+w/2 同旧式）。
    void cityCenter(const City& c, double& wx, double& wy) const;
    // P12：重算全部城市的 baseIndex/AABB/几何中心（快照读档后调用）。
    void recomputeCityGeometry();
    // 注册新城市（锚点格 index，形状由 level + tiling 推导）。占用/陆地/可成城校验由
    // Callers perform placement checks first; returns the new city id.
    // rng 非空且同级多形状（变体>1）时：从"能放下的变体"中随机选（保证同级不同形状
    // 都能出现，2026-08-17 修复：旧逻辑总选第一个变体 → 后续变体永不出现，如 Laves31212
    // 的菱形 6 级城）。rng 为空 → 第一个能放下的变体（测试/兼容路径）。
    int addCity(double level, int index, Rng* rng = nullptr);
    // 锚点 (index) 处放置 level 级城的形状占用检查：界内 ∧ 锚点可成城 ∧ 全部基建格
    // 陆地（含山）∧ 无重叠（cityId==-1）。P12：形状不可跨环绕接缝（界内即含此约束）。
    bool canPlaceCity(double level, int index) const;

    // Populate exact city records for an in-memory random map.
    void populateRandomCities(Rng& rng, double cityDensity, double mountainWeight = 0.3);

    // ---- 建筑注册表（建筑系统规格 §2）----
    // 建筑一格一个；不改变格归属；不产生经济、不占 landCount。
    int buildingCount() const { return static_cast<int>(buildings_.size()); }
    const std::vector<Building>& buildings() const { return buildings_; }
    const Building& building(int id) const { return buildings_[static_cast<size_t>(id)]; }
    Building& building(int id) { return buildings_[static_cast<size_t>(id)]; }
    // 该格建筑 id；无建筑/越界 → -1。
    int buildingAt(int cellIndex) const {
        if (cellIndex < 0 || cellIndex >= cellCount()) return -1;
        return cells_[static_cast<size_t>(cellIndex)].buildingId;
    }
    // 该格建筑；无 → nullptr。
    const Building* buildingPtrAt(int cellIndex) const {
        const int id = buildingAt(cellIndex);
        return id >= 0 ? &buildings_[static_cast<size_t>(id)] : nullptr;
    }
    // 某势力建筑数（灭亡判定用；含全部类型）。
    int buildingCountOf(int factionId) const {
        int n = 0;
        for (const Building& b : buildings_)
            if (b.id >= 0 && b.ownerId == factionId) ++n;
        return n;
    }
    // 注册新建筑（调用方先做放置校验）。id 不回收。
    int addBuilding(BuildingType type, int ownerId, int cellIndex, double facingRad);
    // 移除建筑：清空格子反查 + 从注册表删除。**index 稳定**策略下不真删（否则后续 id 漂移）——
    // 改为标记 id=-1 的墓碑：注册表下标保持不变，遍历时跳过 id<0。
    void removeBuilding(int id);

    // ---- 边要素：河流（§5.2，R9）----
    // 热路径：每次跨格一次 edgeKey（O(1)）+ 有序表 binary_search（河数几百 → ≤10 次比较）。
    bool hasEdgeFeature(int cell, int k, EdgeFeature feature) const;
    bool hasRiverEdge(int cell, int k) const { return hasEdgeFeature(cell, k, EdgeFeature::River); }
    // 便捷版（方形路径备用）：两格之间是否有河；非边邻返回 false。
    bool hasRiverBetween(int cellA, int cellB) const;
    // 规范 (cell,edge)、升序 → 渲染/编辑器遍历。
    const std::vector<MapEdgeRef>& riverEdges() const { return riverEdges_; }
    // 用定义里的河重建运行时索引：校验越界/边界/两侧非陆地/重复（§5.1，R5 严格口径），
    // 失败返回 false 且不改动已有数据。要求 cells_ 已就绪（land 已知）。
    bool setRiversFromDefinition(const std::vector<MapEdgeRef>& rivers, std::string* err = nullptr);

private:
    void updateCityGeometry(City& city);
    // canPlaceCity 的实现；requireAllowed=false 时跳过"锚点可成城"校验（供只校验形状的调用方）。
    bool canPlaceCityImpl(double level, int index, bool requireAllowed) const;
    // 返回 index 处放置 level 级城时**全部**能放下的变体下标（空 = 放不下）。
    // addCity 用它 + rng 随机选，保证同级不同形状都能出现；canPlaceCityImpl 只看是否为空。
    std::vector<int> placeableVariants(double level, int index, bool requireAllowed) const;
    // P1.2：将形状表 cells（世界单位 U 偏移）解析为离散格下标；所有密铺统一。
    // 不做运行时朝向变换；界外格返回 -1。shapeCells 与 placeableVariants 共用。
    std::vector<int> resolveShapeCells(const Config::City::Shape& shape, int anchorIndex) const;
    void clear();

    int width_ = 105;
    int height_ = 95;
    int capitalMinDistance_ = 28;
    Config::Terrain terrain_;   // 地形基图参数（P5 改版）
    Config::City cityConfig_;   // 城市等级形状表（P13/P12；setCityConfig 设置）
    TilingGeom geom_;           // 密铺几何（P12；configure 设置）

    std::vector<MapCell> cells_;  // index = y*width_ + x
    std::vector<int> capitalX_;
    std::vector<int> capitalY_;
    std::vector<int> capitalB_;   // 首都基础格序号
    std::vector<City> cities_;  // 城市注册表（P13）
    std::vector<Building> buildings_;  // 建筑注册表（建筑系统 §2；id 不回收，删除留墓碑 id=-1）
    // 边要素（§5.2）：first = 规范边键，second = EdgeFeature 位掩码；按 key 升序。
    std::vector<std::pair<std::uint64_t, std::uint8_t>> edgeFeatures_;
    // 河流边的规范 (cell,edge)，按 (cell,edge) 升序（渲染/编辑器遍历用；与 edgeFeatures_ 同步构建）。
    std::vector<MapEdgeRef> riverEdges_;
};

}  // namespace lw
