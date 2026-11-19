// Simulation.h — 游戏模拟核心（纯逻辑，无任何渲染/平台依赖）。
// 翻新计划 §3：所有全局状态收敛到本类；无头模式/回放/存档的前提。
// Phase 3: 持有 Map + factions + Rng + entt registry + 空间哈希 + ttime + go_sea 概率；
//          tick() 已接入军队阶段（移动+战斗+死亡）。
#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include <entt/entt.hpp>

#include "core/Config.h"
#include "core/Options.h"
#include "core/Random.h"
#include "sim/SpatialHash.h"
#include "sim/Statistics.h"
#include "sim/components.h"
#include "campaign/Campaign.h"
#include "world/Faction.h"
#include "world/Map.h"

namespace lw {

// 游戏事件（开发计划 P4，思路 6.0.5）：重大事件通用通道。
// **结构化、不含文案**：模拟核心只发 kind + 结构化字段，展示文案（中文、时间前缀、势力名分段）
// 由 UI 层组装（`ui::formatGameEvent`，见 .docs/工程规范.md「展示文本不进模拟核心」）——
// 势力名以 id 传递，渲染端按 id 画名字，不存在"在文案里找名字"的字符串匹配。
// 纯展示：不进快照（与 PlayerIntent 同理）；Application 每帧 takeEvents() → MessagePanel。
enum class GameEventKind {
    FactionAnnihilated,  // 势力灭亡（城市+兵力+特效全灭）：factionId = 灭亡势力
    Unification,         // 统一：factionId = 统一者（联盟统一 = 首个存活成员）、
                         // data = allianceId（-1 = 单势力统一）、factionIds = 全部存活成员
    TechAcquired,        // 取得科技（P8）：factionId = 取得方、data = 科技下标、level = 升级后等级
    CapitalLost,         // 正式首都沦陷（P15：整城易主含首都）：factionId = 沦陷方
    Custom,              // 自定义：literal 原样展示（不做势力名着色）
};

struct GameEvent {
    GameEventKind kind = GameEventKind::Custom;
    int factionId = 0;            // 主体势力（见各 kind 注释）
    int data = 0;                 // 附加量：Unification = allianceId；TechAcquired = 科技下标
    int level = 0;                // 附加量：TechAcquired = 升级后的等级
    std::vector<int> factionIds;  // Unification：全部存活成员（含 factionId，确定性顺序）
    std::string literal;          // 仅 Custom：原样展示文本
    std::uint64_t tick = 0;       // 产生时的逻辑帧
};

// 正式统一判定结果（与 Unification 事件共用同一实现）。仅在当前存活态满足
// “仅一方存活”或“所有存活方同属一个有效联盟”时 achieved=true。
struct SimulationUnificationResult {
    bool achieved = false;
    int factionId = 0;
    int allianceId = -1;
    std::vector<int> factionIds;
};

// 玩家产兵意图（P2）：外部输入，不消耗 Rng、不进快照。
// active/factionId 由 Application 每帧维护（读 Faction.aiId）；selectedType/cityX/cityY
// 为玩家选择（兵种键/城市点击）。PlayerAI 消费它。
// cityX/cityY 为城市【几何中心】世界坐标（可为 .5 等小数；2026-08-07 用户要求选取坐标落在
// 产兵城中央——产兵本身就在中心，选取也须以中心比对；旧版存锚点格 baseX/baseY，中心与
// 锚点混淆）。比较用容差（中心匹配），不用 ==。
// 选择类别（建筑系统 §6.1）：兵种选择与建筑选择**互斥**（同一时刻最多选其中一种），
// 拆除是一种模式（不是 BuildingType）。active/factionId/cityX/cityY 原样保留
// （ProductionAI 与 Application 仍在读）。
enum class SelectKind : int {
    none = 0,      // 未选（= 不产兵）
    unit = 1,      // 选兵种（index = ArmyType）
    building = 2,  // 选建筑（index = BuildingType）
    demolish = 3,     // 拆除模式（index 无意义）
};

struct PlayerIntent {
    bool active = false;         // 本局是否有玩家操控
    int factionId = 0;           // 玩家操控的势力 id
    SelectKind kind = SelectKind::none;  // 当前选择类别（兵种/建筑/拆除互斥）
    int index = -1;              // kind == unit → ArmyType；kind == building → BuildingType
    double cityX = -1.0, cityY = -1.0;  // 选定产兵城中心（世界坐标）；<0 = 未选
    // 兼容读取：kind==unit 时的兵种下标（旧 selectedType 语义）；否则 -1。
    int selectedType() const {
        return kind == SelectKind::unit ? index : -1;
    }
};

class Snapshot;  // replay/Snapshot.h：存档/读档需替换全部内部状态（Phase 6）

// 性能剖析（tick 各阶段墙钟时间累计，纳秒）。纯计时，不消耗 RNG/改状态。
// 阶段名与顺序对应 tick() 内的调用顺序（见 Simulation.cpp tick）。
enum class SimStage : int {
    Movement = 0,   // MovementSystem::update
    BuildingReconcile,  // BuildingReconcileSystem::update（消费拆除记录；见建筑规格 §3）
    PendingSpawn,   // processPendingSpawns
    UnitAction,     // UnitActionSystem::update（兵的周期发射 + 炮塔周期射击）
    Projectile,     // ProjectileSystem::update
    Economy,        // EconomySystem::update
    Building,       // BuildingSystem::update（队首结算 + AI 决策入队）
    Production,     // ProductionSystem::update
    CombatEffect,   // CombatEffectSystem::update
    Death,          // DeathSystem::flush
    Capital,        // CapitalSystem::update
    Tech,           // TechSystem::update
    MiscTick,       // ++tickCount_ 等 bookkeeping（不含 detect）
    Detect,         // detectAnnihilationAndUnification
    Count,
};

struct SimStageProfile {
    std::uint64_t ns = 0;   // 累计纳秒
    std::uint64_t calls = 0;  // 调用次数（= tick 数，除了 detect 为每 tick 一次）
};

// 移动内部细分计时（2026-08 性能分析）：逐兵 moveArmy 内的各子阶段。
// moveLoop 是整个单兵移动调用；combat/enter/conquer/geom 为其中各自累加（粗粒度近似，
// 存在少量调用方边界计时"系统外开销"（如 Rng 调用、position 读取）归入 residual）。
// 仅剖析时（moveProfile!=nullptr）计时；关闭时零开销。
struct MoveProfile {
    std::uint64_t loopNs = 0;      // moveArmy 单兵移动墙体时间（总）
    std::uint64_t combatNs = 0;    // CombatSystem::checkAt（战斗查询）
    std::uint64_t enterNs = 0;     // processEnteredCell（进入格处理：海陆/山地/征服）
    std::uint64_t conquerNs = 0;   // conquerAtIndex（含城市形状逐格征服）
    std::uint64_t geomNs = 0;      // 几何：crossEdge + worldToCell（全密铺统一）
};

struct SimProfile {
    bool enabled = false;
    std::array<SimStageProfile, static_cast<int>(SimStage::Count)> phases;
    // Movement 内部细分（2026-08 分析用）：spatialHash.build / 排序 / 逐兵 move loop。
    std::uint64_t moveHashNs = 0;
    std::uint64_t moveSortNs = 0;
    std::uint64_t moveLoopNs = 0;
    MoveProfile move;  // 逐兵子阶段（仅 MovementSystem 走 makeContext 时启用）
};

class Simulation {
    friend class Snapshot;

public:
    Simulation();
    explicit Simulation(const Config& config, std::uint32_t seed);
    // P6 RNG 分离：mapSeed identifies the generated map; seed drives
    // capitals and the simulation. The two-argument constructor uses seed for both.
    Simulation(const Config& config, std::uint32_t seed, std::uint32_t mapSeed);

    // 加载地图 -> 放置首都 -> 清理统计 -> 建势力（含回合顺序 shuffle 与征服首都）。
    // RNG 消耗顺序见翻新计划 §1.4（地图骰子走 mapRng_、首都/后续走 rng_）。失败（地图缺失等）返回 false。
    bool init();

    // 带选项初始化（开发计划 P1）：options 决定势力出场与产兵 AI（Faction.aiId）。
    // 等价 init() + 设置 options_；禁用势力不征服首都（首都保持中立）。RNG 序列与全启用一致
    // （init 阶段 conquer 的 freeArmyEnabled=false，不消耗 Rng），确定性键 = (seed, config, map, options)。
    bool init(const Options& options);

    // 从关卡初始局势直接安装底图、领土、城市、首都、经济、科技与预置兵。
    // playerFaction 对应 aiId=1，其余参战势力使用默认 AI。整个过程不触发开局战役奖励，
    // 不推进常规产兵角度序列，也不消耗模拟主 RNG。
    bool initScenario(int playerFaction, const ScenarioDefinition& scenario);

    // Inject a generated native definition before init.
    void setMapDefinition(MapDefinition definition) { mapDefinition_ = std::move(definition); }

    // 单步推进模拟（60Hz 逻辑帧）。顺序见翻新计划 §2.10。
    void tick();

    // 按格下标征服（全密铺统一路径；首都多格城逐格征服用）。
    // freeArmyEnabled=false：跳过势力8 免费产兵（init 阶段用，去掉开局免费兵；用户定夺 2026-08）。
    void conquerIndex(int index, int factionId, bool freeArmyEnabled = true);

    std::uint64_t tickCount() const { return tickCount_; }
    const Config& config() const { return config_; }
    const Options& options() const { return options_; }
    // P6：地图随机种子（主面板显示；Snapshot 序列化值，mapRng_ 状态不序列化——init 后不再消费）。
    std::uint32_t mapSeed() const { return mapSeed_; }
    // 玩家产兵意图（P2）：外部输入，不进快照；headless/回放无意图 → 玩家势力不产兵。
    void setPlayerIntent(const PlayerIntent& intent) { playerIntent_ = intent; }
    const PlayerIntent& playerIntent() const { return playerIntent_; }
    // ---- 建筑事项队列（建筑系统 §4；显式 API，与每帧重灌的 PlayerIntent 区分）----
    // 玩家入队是**改变模拟状态的显式调用**（进快照）；PlayerIntent 只表达"当前选中什么"。
    // 校验按规格 §4.2 在**入队时**判定：非法 → 返回 false（不静默丢弃）；队列满 → 告警 + false。
    // 拆除的优先级在 UI 层：点击的格在队列中有建造项 → 直接删除该项（走 demolishQueuedOrder）。
    bool enqueueBuildOrder(int factionId, const BuildOrder& order);
    // 拆除队列中的建造项（不入队、不涉及费用、不退款）。返回是否真的删了一项。
    bool demolishQueuedOrder(int factionId, int cellIndex);
    // 拆除**已建成**建筑（规格 §6.6）：不走队列、**立即生效**、不返还经济、不触发 onDestroy。
    // 校验：格属于该势力（己方领土）∧ 该格有该势力的建筑。返回是否真的拆了一座。
    // 与 enqueueBuildOrder 一样是"改变模拟状态的显式 API"（进快照；不消耗 Rng）。
    bool demolishBuilding(int factionId, int cellIndex);
    // 待拆建筑记录（SimStage::BuildingReconcile 消费；见 world/Faction.h 的 PendingDemolition）。
    std::vector<PendingDemolition>& pendingDemolitions() { return pendingDemolitions_; }
    const std::vector<PendingDemolition>& pendingDemolitions() const { return pendingDemolitions_; }
    Rng& rng() { return *rng_; }
    const Rng& rng() const { return *rng_; }
    // 测试钩子：替换 RNG 实现（如 MockRng 固定 chance 分支）。
    void setRng(std::unique_ptr<Rng> rng) { rng_ = std::move(rng); }
    // 测试钩子：直接设定逻辑帧计数（经济公式单测等用；Phase 6 读档恢复时间时也会用到）。
    void setTickCount(std::uint64_t n) { tickCount_ = n; }
    // 测试钩子：可写配置（单测要造"下海概率为 0"这类极端条件；正式代码只读 config()）。
    Config& configForTest() { return config_; }

    Map& map() { return map_; }
    const Map& map() const { return map_; }
    // 越界 id 抛 std::out_of_range（.at），不再 UB（2026-09 修复 M4）。内部调用方 id 均受控。
    Faction& faction(int id) { return factions_.at(static_cast<size_t>(id)); }
    const Faction& faction(int id) const { return factions_.at(static_cast<size_t>(id)); }
    const std::vector<Faction>& factions() const { return factions_; }
    std::vector<Faction>& factions() { return factions_; }
    int factionCount() const { return static_cast<int>(factions_.size()); }
    const std::vector<int>& selectedFactionIds() const { return selectedFactionIds_; }
    int factionIdForTurnIndex(int index) const {
        return index >= 0 && index < static_cast<int>(selectedFactionIds_.size())
                   ? selectedFactionIds_[static_cast<size_t>(index)]
                   : 0;
    }
    const std::vector<int>& turnOrder() const { return turnOrder_; }
    std::vector<int>& turnOrder() { return turnOrder_; }  // 经济阶段洗牌回合顺序用
    const std::vector<PendingSpawn>& pendingSpawns() const { return pendingSpawns_; }
    std::vector<PendingSpawn>& pendingSpawns() { return pendingSpawns_; }

    entt::registry& registry() { return registry_; }
    const entt::registry& registry() const { return registry_; }
    SpatialHash& spatialHash() { return spatialHash_; }
    const SpatialHash& spatialHash() const { return spatialHash_; }
    double goSeaProbability() const { return goSeaProbability_; }
    std::vector<DeathEvent>& deaths() { return deaths_; }
    const std::vector<DeathEvent>& deaths() const { return deaths_; }
    // P11 统计（纯计数；系统经 sim.stats() 记录击杀/占领/产兵）。
    Statistics& stats() { return stats_; }
    const Statistics& stats() const { return stats_; }
    // 性能剖析（可选，默认关闭）：按 tick 各阶段累计墙钟纳秒，供无头性能分析定位热点。
    // 纯计时、不消耗 RNG、不改任何状态 → 不影响确定性/基线 hash。开启后 tick() 内每阶段
    // 计时；关闭时仅一次 bool 判断（零度量开销）。
    void enableProfiling() { profiler_.enabled = true; }
    SimProfile& profile() { return profiler_; }
    const SimProfile& profile() const { return profiler_; }
    void resetProfile() { profiler_ = SimProfile{}; }
    // 取出并清空死亡事件（DeathSystem 使用）。
    std::vector<DeathEvent> takeDeaths();

    // P4 事件通道：压入事件（系统/检测产生；纯展示，不进快照）。
    void pushEvent(GameEvent ev) { events_.push_back(std::move(ev)); }
    // 取出并清空事件（Application 每帧 drain 到 MessagePanel）。
    std::vector<GameEvent> takeEvents();
    // P15：玩家/AI 指定候补新都（external input 修改游戏状态，随 CapitalState 入快照）。
    // 仅无正式首都时可用（有正式首都 → 不动作）；城市须己方。指定后由 CapitalSystem 在窗口
    // 期满（或 immediateRelocate 态下）执行正式迁都。返回是否生效。
    bool setDesignatedCapital(int factionId, int cityId);
    // P8：玩家科研三选一结算（external input；techIndex=-1=跳过，否则须在候选内才应用）。
    // 结算：应用 → 清点 + 阈值提升 + 升级；跳过 → 只清点（**阈值/等级不变**，2026-08
    // 细节改进：跳过不罚阈值）。两种情况都清除待选（科研机会消耗一次）。返回是否生效。
    bool choosePlayerTech(int techIndex);
    // P4 灭亡/统一检测：tick 末尾调用（也暴露给单测直接调用）。纯逻辑，不消耗 Rng。
    // 灭亡：alive && cityCount==0 && 无兵 && 无特效 → 置 alive=false + FactionAnnihilated。
    // 统一：alive 势力数 == 1，或剩余 alive 势力同属一个联盟（allianceId 非负且一致）
    // → 恰一次 Unification（文案为"势力 X 统一天下"或"联盟 N（A、B）统一天下"）。
    void detectAnnihilationAndUnification();
    // 当前存活态的统一结果。detectAnnihilationAndUnification 与关卡目标共用此判定，
    // 不改变状态、不消耗 Rng。
    SimulationUnificationResult unificationResult() const;
    // 该势力当前活兵数 / 特效数（灭亡判定用；registry 视图统计，不消耗 Rng）。
    int countArmies(int factionId) const;
    int countEffects(int factionId) const;

    // 创建实体：实体 id 单调递增（不依赖 entt 空闲列表回收）→ 快照读档后 id 分配完全确定，
    // 继续模拟与直跑逐帧一致（Phase 9 修：读档后新实体 id 分歧导致 RNG/级联漂移）。
    entt::entity createEntity() { return registry_.create(entt::entity{nextEntityId_++}); }

private:
    void initFactions();
    bool initScenarioInPlace(int playerFaction, const ScenarioDefinition& scenario);
    void initializeSpawnAngles();
    void initializeSpawnAngles(Rng& rng);
    void processPendingSpawns();

    Config config_;
    Options options_;            // 菜单选项（P1；headless/默认 = 全启用 aiId=0）
    PlayerIntent playerIntent_;  // 玩家产兵意图（P2；不进快照）
    std::unique_ptr<Rng> rng_;   // 主种子（首都放置 + 一切后续）
    std::optional<MapDefinition> mapDefinition_;
    std::uint32_t mapSeed_ = 0;    // 地图种子值（显示/快照用）
    Map map_;
    std::vector<Faction> factions_;
    std::vector<int> selectedFactionIds_;  // 本局选入势力，顺序与选项/回合索引一致
    std::vector<int> turnOrder_;  // 选入势力列表下标的排列（原版 faction_solve_order）
    std::vector<PendingSpawn> pendingSpawns_;  // 势力8 免费兵待办（tick 末落地）
    // 建筑系统 §3：格易主时只记录待拆建筑，由 SimStage::BuildingReconcile 消费（幂等）。
    std::vector<PendingDemolition> pendingDemolitions_;
    std::vector<DeathEvent> deaths_;
    entt::registry registry_;
    SpatialHash spatialHash_;
    double goSeaProbability_ = 1.0;  // 原版 go_sea_probability
    std::uint64_t tickCount_ = 0;    // 原版 ttime
    std::uint32_t nextEntityId_ = 1; // 实体 id 单调分配器（见 createEntity 注）
    // P4 事件通道：events_ 纯展示（不进快照）；unificationEmitted_ 防重复发统一事件。
    std::vector<GameEvent> events_;
    bool unificationEmitted_ = false;
    // P11：统计（击杀/占领/产兵，截止到统一）。序列化入快照。
    Statistics stats_;
    SimProfile profiler_;  // 性能剖析（可选，默认关闭；见 enableProfiling）
};

}  // namespace lw
