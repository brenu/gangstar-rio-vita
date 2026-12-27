/* Diagnostic (GANGSTAR_FUNC_TIMING): release-build inclusive cost of chosen
 * engine functions, logged per frame with the release fps line. Outermost
 * calls only; nested calls of the same function are not double counted. */
#if defined(GANGSTAR_FUNC_TIMING) && defined(__vita__)
#include "gangstar_startup_trampoline.h"
#include "utils/logger.h"
#include <kubridge.h>
#include <so_util/so_util.h>
#include <psp2/kernel/processmgr.h>
#include <stdio.h>
#include <string.h>
extern so_module so_mod;

typedef struct { uint32_t offset; const char *name; } Target;
static const Target targets[] = {
#if GANGSTAR_FUNC_TIMING_ZOOM == 4   // drawing; vitaGL's stages are added by the report
    {0x885118, "GLDriver::drawImpl"},
    {0x88642c, "Draw::renderStates"},
    {0x87f6a0, "Draw::materialParameters"},
    {0x87dcf8, "Draw::automaticParameters"},
    {0x87d2d4, "Draw::setupArrays"},
    {0x885be0, "Draw::drawPrimitives"},
#elif GANGSTAR_FUNC_TIMING_ZOOM == 9   // the on-screen interface
    {0xa1f5dc, "UI::RenderFX::render"},
    {0x9eab04, "UI::Root::display"},
    {0x9e2bf4, "UI::beginDisplay"},
    {0x9e3158, "UI::endDisplay"},
    {0x9f8040, "UI::Sprite::display"},
    {0x9f2fc4, "UI::Shape::display"},
    {0xa0d3d0, "UI::EditText::display"},
    {0xa129f8, "UI::EditText::formatText"},
    {0xa0a5ac, "UI::Text::display"},
    {0x9e454c, "UI::draw_mesh_primitive"},
    {0x9e52d4, "UI::draw(RenderCache)"},
    {0x9e5b50, "UI::drawBitmap"},
    {0x9de7d0, "UI::Buffered::flush"},
    {0x9de4d0, "UI::applyMaskState"},
    {0x9e74ec, "UI::beginSubmitMask"},
    {0x9e6e74, "UI::render_mask_intersection"},
    {0x9e3214, "UI::beginEffect"},
    {0x9e79e4, "UI::isVisible"},
    {0x434ff0, "UI::MiniMap::draw2d"},
    {0x885118, "GLDriver::drawImpl"},
    {0x5e8f08, "UI::ASprite::Renderer::End"},
    {0x4232e8, "UI::CHudManager::update"},
    {0xa1d39c, "UI::RenderFX::update"},
#elif GANGSTAR_FUNC_TIMING_ZOOM == 8   // the same inside smaller drawing functions
    {0x473118, "SkyBox::render"},
    {0x41405c, "City::render"},
    {0x4172d8, "City::flushBatch"},
    {0x66d7c0, "registerNodes"},
    {0x7cb704, "Mesh::render"},
    {0x777f98, "setMaterial"},
    {0x67a464, "AnimationTraversal"},
#elif GANGSTAR_FUNC_TIMING_ZOOM == 7   // every step inside these functions: see steps_install
    {0x3964d4, "App::_Draw"},
    {0x46a5e0, "Scene::drawAll"},
    {0x3ab008, "GS3DStuff::update"},
#elif GANGSTAR_FUNC_TIMING_ZOOM == 6   // the parts of drawing a frame
    {0x3964d4, "App::_Draw"},
    {0x46a5e0, "Scene::drawAll"},
    {0x469acc, "Scene::drawAllLowRes"},
    {0x66ef2c, "SceneManager::drawAll"},
    {0x66e2c8, "SceneManager::renderLists"},
    {0x66e8e0, "SceneManager::renderListsCompile"},
    {0x66d7c0, "SceneManager::registerNodes"},
    {0x48d074, "sort default"},
    {0x48ecc0, "sort transparent"},
    {0x6a3094, "sort render data"},
    {0x41405c, "City::render"},
    {0x4172d8, "City::flushBatch"},
    {0x7cb704, "Mesh::render"},
    {0x7c9dd4, "LODMesh::render"},
    {0x7c76cc, "Particles::render"},
    {0x473118, "SkyBox::render"},
    {0x3ef984, "UpdateBillboards"},
    {0x469780, "ComputeFadeParameters"},
    {0x779a20, "Driver::draw"},
    {0x885118, "GLDriver::drawImpl"},
    {0x777f98, "Driver::setMaterial"},
    {0x779534, "Driver::drawPendingBatch"},
    {0x50c1e4, "PostEffects::PreDraw"},
    {0x50c39c, "PostEffects::PostDraw"},
    {0x50c764, "PostEffects::Water"},
    {0x5bb6f8, "MenuMgr::Render"},
    {0x5c57e0, "MenuMgr::DrawBlur"},
    {0x4623d0, "StoryManager::draw"},
    {0x556770, "ScriptManager::draw"},
    {0x434ff0, "MiniMap::draw2d"},
    {0xa1d39c, "RenderFX::update"},
    {0xa1f5dc, "RenderFX::render"},
    {0x5e8f08, "ASprite::Renderer::End"},
    {0x67a464, "AnimationTraversal"},
    {0x7bfe88, "SoftwareSkin::skin"},
    {0x816730, "ModularMesh::prepare"},
#elif GANGSTAR_FUNC_TIMING_ZOOM == 3   // physics step
    {0x96cc78, "b2World::Step"},
    {0x96a68c, "Phys::Collide"},
    {0x96c174, "Phys::Solve"},
    {0x96caf8, "Phys::SolveTOI"},
    {0x96c5cc, "Phys::SolveTOI(body)"},
    {0x96a7f8, "Phys::FindNewContacts"},
    {0x977328, "Phys::IslandSolve"},
    {0x96b774, "Phys::SynchronizeFixture"},
    {0x967374, "Phys::TreeMoveProxy"},
    {0x96e084, "Phys::ContactUpdate"},
    {0x978794, "Phys::SolveVelocity"},
    {0x978ca0, "Phys::SolvePosition"},
    {0x96ad68, "Phys::AddPair"},
#elif GANGSTAR_FUNC_TIMING_ZOOM == 5   // stalls while driving, and the parts of a frame nothing else explains
    {0x397aa4, "App::Update"},
    {0x39756c, "App::_Update"},
    {0x3964d4, "App::_Draw"},
    {0x3ab008, "GS3DStuff::update"},
    {0x46a5e0, "Scene::drawAll"},
    // Frame loop, outside the update and the drawing.
    {0x374f20, "Loop::glf App::Update"},
    {0x81d26c, "Loop::IDevice::run"},
    {0x8fb024, "Thread::Sleep"},
    {0x7b3478, "Job::constructMaterial"},
    {0x758500, "Job::getTextureInternal"},
    {0x75900c, "Job::loadTextureFromFile"},   // its fourth word is the name: see note()
    {0x75df00, "Job::ITexture::setData"},
    {0x757fe0, "Tex::getImageLoader"},
    {0x76a738, "Tex::loadData"},
    {0x764064, "Tex::headerDDS"},
    {0x765d20, "Tex::headerPVR"},
    {0x77a8c8, "Tex::recreateTexture"},
    {0x75e4c4, "Tex::bind"},
    {0x882568, "Tex::updateData"},
    // Game update.
    {0x4b0df4, "Upd::Player::Update"},
    {0x4dffbc, "Upd::Car::Update"},
    {0x3cbda8, "Upd::LevelObject::Update"},
    {0x56e22c, "Upd::Character::render"},
    {0x4b1be4, "Upd::Player::setVehicle"},
    {0x3b7a88, "Upd::streamingUpdate"},
    {0x3a7e2c, "Upd::IsAllStreamingDone"},
    {0x3d7644, "Upd::ResetPlaneGrounds"},
    {0x3e69d0, "Upd::reclaimGarbage"},
    {0x5df34c, "Upd::GameObjectManager::purge"},
    {0x5df3ac, "Upd::removeFromGame"},
    {0x3b38dc, "Upd::checkForDespawn"},
    {0x5defdc, "Upd::GameObjectManager::disable"},
    {0x5def38, "Upd::GameObjectManager::enable"},
    {0x5631ac, "Upd::trimAllInOnes"},
    {0x967b58, "Upd::Rebalance"},
    {0x4893b4, "Upd::EnvZoneMgr::Update"},
    {0x4bf100, "Upd::SpawnMgr::Update"},
    {0x3eeec0, "Upd::World::UpdateStreaming"},
    {0x56afb8, "Upd::Character::Update"},
    {0x621854, "Upd::Vehicle::Update"},
    {0x96cc78, "Upd::b2World::Step"},
    {0x3e0718, "Upd::PhysicAttributes::Update"},
    {0x5553b8, "Upd::ScriptManager::update"},
    {0x481d94, "Upd::RandomEncounter::update"},
    {0x502d28, "Upd::CameraManager::update"},
    {0x4232e8, "Upd::CHudManager::update"},
    // Taking a person, car or prop out of the game.
    {0x5dd5f0, "Remove::RemoveAndDestroy"},
    {0x5dec08, "Remove::SetInteraction"},
    {0x4c23fc, "Remove::releaseSpawnObject"},
    {0x7b1504, "Remove::~CColladaDatabase"},
    {0x3e6294, "Remove::NodeManager::manage"},
    // Finding objects by name, locking a script, and the stages of a save.
    {0x482a14, "Find::Script::findObject"},
    {0x5dd6cc, "Find::GetGameObjectByName"},
    {0x5de8d4, "Find::RemoveAlias"},
    {0x483078, "Lock::Script::rewind"},
    {0x5deba8, "Lock::ReleaseOwnedObjects"},
    {0x48280c, "Lock::RandomEncounter::Stop"},
    {0x482384, "Lock::despawnEncounter"},
    {0x47cc3c, "Lock::SideMission::stop"},
    {0x452460, "Save::WriteBlock"},
    {0x532004, "Save::Hash"},
    {0x53207c, "Save::Encrypt"},
    {0x535ad8, "Save::FileStream::open"},
    {0x535da0, "Save::FileStream::Write"},
    {0x535d30, "Save::FileStream::Close"},
    // Saving when a script ends, and what a person's update spends time in.
    {0x457600, "Save::SampleAndSave"},
    {0x458d90, "Save::SampleAndSaveScripts"},
    {0x483360, "Save::Script::finalize"},
    {0x59009c, "Upd::Character::updateState"},
    {0x5cc540, "Upd::Mission::update"},
    // Building one new person, car or prop.
    {0x5dd528, "Spawn::SpawnGameObject"},
    {0x5dd464, "Spawn::CreateFromMetatype"},
    {0x482270, "Spawn::spawnEncounter"},
    {0x3e63a4, "Spawn::NodeManager::grab"},
    {0x563194, "Spawn::grabAllInOne"},
    {0x5633ec, "Spawn::dropAllInOne"},
    {0x391118, "Spawn::ConstructScene"},
    {0x7b0fec, "Spawn::CColladaDatabase"},
    {0x7bdb98, "Spawn::ResFileManager::get"},
    {0x7b9d3c, "Spawn::constructScene"},
    {0x7ce39c, "Spawn::onPostLoad"},
    {0x7ce548, "Spawn::attachSkin"},
    {0x80ed98, "Spawn::createMaterial"},
    {0x80eab0, "Spawn::createMaterialRenderer"},
    {0x80fab0, "Spawn::createSkin"},
    {0x80fc20, "Spawn::createModularSkin"},
    {0x80e728, "Spawn::createAnimator"},
    {0x7bb2a0, "Spawn::constructAnimationSet"},
    {0x3d6f28, "Spawn::PhysicAttributes::Init"},
    {0x5df19c, "Spawn::delayedDelete"},
    // Drawing.
    {0x434ff0, "Draw::MiniMap::draw2d"},
    {0xa1f5dc, "Draw::RenderFX::render"},
    {0x5e8f08, "Draw::ASprite::Renderer::End"},
    {0x3ef984, "Draw::UpdateBillboards"},
    {0x66d7c0, "Draw::registerNodes"},
    {0x473118, "Draw::SkyBox"},
    {0x777f98, "Draw::setMaterial"},
    {0x67a464, "Draw::AnimationTraversal"},
    {0x885118, "Draw::GLDriver::drawImpl"},
#elif !defined(GANGSTAR_FUNC_TIMING_ZOOM)
    {0x397aa4, "App::Update"},
    {0x39756c, "App::_Update"},
    {0x3964d4, "App::_Draw"},
    {0x46a5e0, "Scene::drawAll"},
    {0x469acc, "Scene::drawAllLowRes"},
    {0x5baf28, "MenuMgr::Update"},
    {0x5bb6f8, "MenuMgr::Render"},
    {0xa1d39c, "RenderFX::update"},
    {0xa1f5dc, "RenderFX::render"},
    {0x434e78, "MiniMap::update"},
    {0x434ff0, "MiniMap::draw2d"},
    {0x3b7a88, "GS3DStuff::streamingUpdate"},
    {0x39fc3c, "App::updateDelayedTasks"},
    {0x4b0df4, "Player::Update"},
    {0x4dffbc, "Car::Update"},
    {0x3cbda8, "LevelObject::Update"},
    {0x7c76cc, "Particles::render"},
    {0x465f30, "TrailMgr::Render"},
    {0x3cf970, "UpdateDestructibles"},
    {0x47ccf8, "SideMissionManager::update"},
    {0x481d94, "RandomEncounter::update"},
    {0x5df34c, "GameObjectManager::purge"},
    {0x50c39c, "PostEffects::PostDraw"},
    {0x43e47c, "ControlManager::update"},
    {0x3ab008, "GS3DStuff::update"},
    {0x56afb8, "Character::Update"},
    {0x44e200, "AIController::update"},
    {0x4e0208, "Car::UpdatePhysic"},
    {0x621854, "Vehicle::Update"},
    {0x67a464, "AnimationTraversal"},
    {0x7bfe88, "SoftwareSkin::skin"},
    {0x4ce064, "CharacterAnimator::updateAnimation"},
    {0x3d8750, "SetHeightAttributes"},
    {0x3e0a88, "UpdateStaticCollisions"},
    {0x816730, "ModularMesh::prepare"},
    {0x885118, "GLDriver::drawImpl"},
    {0x473118, "SkyBox::render"},
    {0x7fb430, "Pose::computeValuesEx"},
    {0x7fc778, "Pose::applyValuesEx"},
    {0x7e0948, "Pose::blenderCompute"},
    {0x7e00ac, "Pose::blenderApply"},
    {0x7fb2cc, "Pose::getAnimationData"},
    {0x4505f4, "AI::Predicate::evaluate"},
    {0x483184, "AI::Script::updateAI"},
    {0x5553b8, "ScriptManager::update"},
    {0x3e0718, "PhysicAttributes::Update"},
    {0x96cc78, "b2World::Step"},
    {0x3e5850, "SceneNodeManager::update"},
    {0x4893b4, "EnvZoneMgr::Update"},
    {0x4ab804, "NPCRoundRobin::Update"},
    {0x4bf100, "SpawnMgr::Update"},
    {0x502d28, "CameraManager::update"},
    {0x56e650, "Character::updateSceneNode"},
    {0x3eeec0, "World::UpdateStreaming"},
    {0x66d558, "SceneManager::update"},
    {0x66d7c0, "SceneManager::registerNodes"},
#else   // object collection; 2 also times calls so short that timing them inflates the rest
    {0x66d7c0, "SceneManager::registerNodes"},
    {0x4663f4, "Culler::streamedBlocks"},
    {0x6e5a4c, "Culler::sceneTree"},
    {0x455054, "Culler::getFrustumBoxes"},
    {0x401384, "Culler::flushSubData"},
    {0x7cb2a4, "Node::colladaMeshRegister"},
    {0x68420c, "Node::meshRegister"},
    {0x7c98c8, "Node::lodMeshRegister"},
    {0x67a464, "AnimationTraversal"},
#if GANGSTAR_FUNC_TIMING_ZOOM > 1
    {0x413df0, "Block::register"},
    {0x3fdc00, "Block::getSegment"},
    {0x3faa18, "Block::cellIterators"},
    {0x6e59b4, "Node::cull"},
    {0x6b0998, "Node::frustumTest"},
#endif
#endif
};
#define N (sizeof(targets) / sizeof(targets[0]))
#define HOOKS 100
static uintptr_t original[HOOKS];
static uint64_t spent[HOOKS]; static unsigned calls[HOOKS], depth[HOOKS];
// The slowest frame of the window: what each function took in that one frame.
static uint64_t frame_start[HOOKS]; static unsigned worst_frame_us, in_worst[HOOKS];

// Twelve argument words: four registers and eight from the stack. Some targets
// take nine (Draw::materialParameters); extra words are harmless, missing ones
// are not, since the target would read junk from this hook's own frame.
typedef uint32_t W;
typedef uint64_t (*Fn)(W, W, W, W, W, W, W, W, W, W, W, W);
// Sleep and a few others also run on other threads, whose time is not the frame's.
#if GANGSTAR_FUNC_TIMING_ZOOM == 5
int gangstar_wait_is_main(void);
#define ELSEWHERE !gangstar_wait_is_main()
#else
#define ELSEWHERE 0
#endif
#if GANGSTAR_FUNC_TIMING_ZOOM == 5
// Texture files loaded in this frame, and what the slowest frame was waiting for.
#include "gangstar_wait_perf.h"
#include <psp2/kernel/threadmgr.h>
typedef struct { char name[80]; unsigned us; } Loaded;
static Loaded loaded[4], worst_loaded[4]; static unsigned loads, worst_loads;
static GangstarWaitEvent worst_waits[RIO_WAIT_KINDS]; static GangstarWaitPerf worst_sums;
static uint64_t ran_before; static unsigned worst_ran;
// Model files loaded on the game thread: how much of it was work and how much waiting for the card.
extern uint64_t rio_main_read_us; extern unsigned rio_main_read_bytes; extern uint64_t rio_main_read_first;   // card reads by the game thread
static uint64_t model_read; static unsigned model_bytes;
static void begin(unsigned n) { if (targets[n].offset == 0x7bdb98) { model_read = rio_main_read_us; model_bytes = rio_main_read_bytes; rio_main_read_first = 0; } }
static void note(unsigned n, W third, W name, uint64_t us) {
    if (targets[n].offset == 0x7bdb98) {
        static unsigned lines;
        if (us >= 2000 && third && lines < 3000) { ++lines; l_warn("RIO_MODEL_LOAD us=%u read_us=%u read_bytes=%u first=%u name=%.90s", (unsigned)us, (unsigned)(rio_main_read_us - model_read),
            rio_main_read_bytes - model_bytes, (unsigned)rio_main_read_first, (const char *)third); }
        return;
    }
    if (targets[n].offset != 0x75900c || !name) return;
    unsigned k = 0; ++loads;
    for (unsigned i = 1; i < 4; ++i) if (loaded[i].us < loaded[k].us) k = i;
    if (us <= loaded[k].us) return;
    loaded[k].us = (unsigned)us; strncpy(loaded[k].name, (const char *)name, sizeof(loaded[k].name) - 1);
}
// The longest stretch of a frame with no timed function starting or ending, and
// what it lies between: finds stalls in code that has no timer of its own.
static uint64_t last_mark; static unsigned last_place;
static struct { unsigned us, from, to; } gap, worst_gap;
static void mark(unsigned place, uint64_t now) {   // function * 2, +1 when it ended
    const unsigned us = (unsigned)(now - last_mark);
    if (last_mark && us > gap.us) { gap.us = us; gap.from = last_place; gap.to = place; }
    last_mark = now; last_place = place;
}
static void frame_waits(int worst) {
    SceKernelThreadInfo info = {.size = sizeof(info)};
    const uint64_t ran = sceKernelGetThreadInfo(sceKernelGetThreadId(), &info) < 0 ? 0 : info.runClocks;
    if (worst) {
        worst_gap = gap;
        worst_ran = (unsigned)(ran - ran_before); worst_sums = gangstar_wait_stats(); worst_loads = loads;
        memcpy(worst_loaded, loaded, sizeof(loaded));
        for (unsigned k = 0; k < RIO_WAIT_KINDS; ++k) worst_waits[k] = gangstar_wait_longest(k);
    }
    gap.us = 0; ran_before = ran; loads = 0; memset(loaded, 0, sizeof(loaded));
}
static void waits_report(void) {
    static const char *const kinds[RIO_WAIT_KINDS] = {"sleep", "mutex", "cond", "sem", "file", "net", "native"};
    l_warn("RIO_WORST_FRAME us=%u ran_us=%u texture_files=%u", worst_frame_us, worst_ran, worst_loads);
    if (worst_gap.us) l_warn("RIO_WORST_GAP us=%u from=%s:%s to=%s:%s", worst_gap.us, targets[worst_gap.from / 2].name,
        worst_gap.from & 1 ? "end" : "start", targets[worst_gap.to / 2].name, worst_gap.to & 1 ? "end" : "start");
    for (unsigned k = 0; k < RIO_WAIT_KINDS; ++k) if (worst_sums.us[k] >= 1000) {
        const GangstarWaitEvent *e = &worst_waits[k];
        l_warn("RIO_WORST_WAIT kind=%s us=%u calls=%u longest_us=%u op=%s caller=%x owner=%x owner_site=%x path=%s", kinds[k],
            (unsigned)worst_sums.us[k], worst_sums.calls[k], (unsigned)e->us, e->operation ? e->operation : "-",
            (unsigned)(e->caller - so_mod.text_base), (unsigned)e->observed_owner,
            e->owner_acquire_site ? (unsigned)(e->owner_acquire_site - so_mod.text_base) : 0, e->path);
    }
    for (unsigned i = 0; i < 4; ++i) if (worst_loaded[i].us) l_warn("RIO_WORST_TEXTURE us=%u name=%s", worst_loaded[i].us, worst_loaded[i].name);
}
#else
#define note(n, third, name, us) ((void)0)
#define begin(n) ((void)0)
#if GANGSTAR_FUNC_TIMING_ZOOM == 7 || GANGSTAR_FUNC_TIMING_ZOOM == 8
static void step_mark(unsigned place, uint64_t now);
#define mark(place, now) step_mark(place, now)
#else
#define mark(place, now) ((void)0)
#endif
#endif
#define HOOK(n) static uint64_t h##n(W a, W b, W c, W d, W e, W f, W g, W h, W i, W j, W k, W l) { \
    if (ELSEWHERE || depth[n]) return ((Fn)original[n])(a, b, c, d, e, f, g, h, i, j, k, l); \
    uint64_t t = sceKernelGetProcessTimeWide(); ++depth[n]; mark(n * 2, t); begin(n); \
    uint64_t r = ((Fn)original[n])(a, b, c, d, e, f, g, h, i, j, k, l); \
    --depth[n]; const uint64_t end = sceKernelGetProcessTimeWide(); mark(n * 2 + 1, end); t = end - t; spent[n] += t; ++calls[n]; note(n, c, d, t); return r; }
HOOK(0) HOOK(1) HOOK(2) HOOK(3) HOOK(4) HOOK(5) HOOK(6) HOOK(7) HOOK(8) HOOK(9)
HOOK(10) HOOK(11) HOOK(12) HOOK(13) HOOK(14) HOOK(15) HOOK(16) HOOK(17) HOOK(18) HOOK(19)
HOOK(20) HOOK(21) HOOK(22) HOOK(23) HOOK(24) HOOK(25) HOOK(26) HOOK(27) HOOK(28) HOOK(29)
HOOK(30) HOOK(31) HOOK(32) HOOK(33) HOOK(34) HOOK(35) HOOK(36) HOOK(37) HOOK(38) HOOK(39)
HOOK(40) HOOK(41) HOOK(42) HOOK(43) HOOK(44) HOOK(45) HOOK(46) HOOK(47) HOOK(48) HOOK(49)
HOOK(50) HOOK(51) HOOK(52) HOOK(53) HOOK(54) HOOK(55) HOOK(56) HOOK(57) HOOK(58) HOOK(59)
HOOK(60) HOOK(61) HOOK(62) HOOK(63) HOOK(64) HOOK(65) HOOK(66) HOOK(67) HOOK(68) HOOK(69)
HOOK(70) HOOK(71) HOOK(72) HOOK(73) HOOK(74) HOOK(75) HOOK(76) HOOK(77) HOOK(78) HOOK(79)
HOOK(80) HOOK(81) HOOK(82) HOOK(83) HOOK(84) HOOK(85) HOOK(86) HOOK(87) HOOK(88) HOOK(89)
HOOK(90) HOOK(91) HOOK(92) HOOK(93) HOOK(94) HOOK(95) HOOK(96) HOOK(97) HOOK(98) HOOK(99)
static const uintptr_t hooks[] = {
    (uintptr_t)h0, (uintptr_t)h1, (uintptr_t)h2, (uintptr_t)h3, (uintptr_t)h4, (uintptr_t)h5,
    (uintptr_t)h6, (uintptr_t)h7, (uintptr_t)h8, (uintptr_t)h9, (uintptr_t)h10, (uintptr_t)h11,
    (uintptr_t)h12, (uintptr_t)h13, (uintptr_t)h14, (uintptr_t)h15, (uintptr_t)h16, (uintptr_t)h17,
    (uintptr_t)h18, (uintptr_t)h19, (uintptr_t)h20, (uintptr_t)h21, (uintptr_t)h22, (uintptr_t)h23,
    (uintptr_t)h24, (uintptr_t)h25, (uintptr_t)h26, (uintptr_t)h27, (uintptr_t)h28, (uintptr_t)h29,
    (uintptr_t)h30, (uintptr_t)h31, (uintptr_t)h32, (uintptr_t)h33, (uintptr_t)h34, (uintptr_t)h35,
    (uintptr_t)h36, (uintptr_t)h37, (uintptr_t)h38, (uintptr_t)h39, (uintptr_t)h40, (uintptr_t)h41, (uintptr_t)h42, (uintptr_t)h43, (uintptr_t)h44, (uintptr_t)h45,
    (uintptr_t)h46, (uintptr_t)h47, (uintptr_t)h48, (uintptr_t)h49, (uintptr_t)h50, (uintptr_t)h51,
    (uintptr_t)h52, (uintptr_t)h53, (uintptr_t)h54, (uintptr_t)h55, (uintptr_t)h56, (uintptr_t)h57,
    (uintptr_t)h58, (uintptr_t)h59,
    (uintptr_t)h60, (uintptr_t)h61, (uintptr_t)h62, (uintptr_t)h63, (uintptr_t)h64, (uintptr_t)h65,
    (uintptr_t)h66, (uintptr_t)h67, (uintptr_t)h68, (uintptr_t)h69, (uintptr_t)h70, (uintptr_t)h71,
    (uintptr_t)h72, (uintptr_t)h73, (uintptr_t)h74, (uintptr_t)h75, (uintptr_t)h76, (uintptr_t)h77,
    (uintptr_t)h78, (uintptr_t)h79,
    (uintptr_t)h80, (uintptr_t)h81, (uintptr_t)h82, (uintptr_t)h83, (uintptr_t)h84, (uintptr_t)h85,
    (uintptr_t)h86, (uintptr_t)h87, (uintptr_t)h88, (uintptr_t)h89, (uintptr_t)h90, (uintptr_t)h91,
    (uintptr_t)h92, (uintptr_t)h93, (uintptr_t)h94, (uintptr_t)h95, (uintptr_t)h96, (uintptr_t)h97,
    (uintptr_t)h98, (uintptr_t)h99,
};
_Static_assert(sizeof(hooks) / sizeof(hooks[0]) >= N, "one hook per target");

#if GANGSTAR_FUNC_TIMING_ZOOM == 7 || GANGSTAR_FUNC_TIMING_ZOOM == 8
/* Each call inside a function, direct or through a pointer, is a checkpoint. The time from one to the
 * next (the call itself and what follows it) goes to the first of the two, and
 * the last one runs to the end of the function. */
#define STEPS_MAX 1100
static const struct { uint32_t begin, end; } step_ranges[] = {   // in the order of `targets`
#if GANGSTAR_FUNC_TIMING_ZOOM == 8
    {0x473118, 0x4738b0}, {0x41405c, 0x4144a0}, {0x4172d8, 0x417850}, {0x66d7c0, 0x66d948}, {0x7cb704, 0x7cbab4}, {0x777f98, 0x778204}, {0x67a464, 0x67a634}
#else
    {0x3964d4, 0x39756c}, {0x46a5e0, 0x46be18}, {0x3ab008, 0x3ad224}
#endif
};
#define RANGES (sizeof(step_ranges) / sizeof(step_ranges[0]))
static struct { uint32_t at, target; unsigned range, calls; uint64_t us; } step_sites[STEPS_MAX];
static unsigned step_count, step_last[RANGES]; static uint64_t step_began[RANGES];
static void step_note(unsigned i) {
    const uint64_t now = sceKernelGetProcessTimeWide(); const unsigned k = step_sites[i].range;
    if (step_last[k]) { step_sites[step_last[k] - 1].us += now - step_began[k]; ++step_sites[step_last[k] - 1].calls; }
    step_last[k] = i + 1; step_began[k] = sceKernelGetProcessTimeWide();
}
static void step_mark(unsigned place, uint64_t now) {
    const unsigned k = place / 2;
    if ((place & 1) && step_last[k]) { step_sites[step_last[k] - 1].us += now - step_began[k]; ++step_sites[step_last[k] - 1].calls; }
    step_last[k] = 0;
}
static void steps_install(void) {
    for (unsigned k = 0; k < RANGES; ++k) for (uint32_t at = step_ranges[k].begin; at < step_ranges[k].end; at += 4) {
        const uintptr_t address = so_mod.text_base + at; const uint32_t word = *(const uint32_t *)address;
        const uint32_t next = ((const uint32_t *)address)[1];
        const int direct = word >> 24 == 0xeb;
        const int loaded = word == 0xe1a0e00fu && (next & 0xff70f000u) == 0xe510f000u;   // mov lr, pc; ldr pc, [...]
        const int by_register = (word & 0xfffffff0u) == 0xe12fff30u && (word & 15) < 13;     // blx rN
        if ((!direct && !loaded && !by_register) || step_count == STEPS_MAX) continue;
        const uint32_t target = direct ? (uint32_t)(address + 8 + (uint32_t)((int32_t)(word << 8) >> 6)) : 0;
        const uintptr_t to = (so_mod.patch_head + 3) & ~(uintptr_t)3;
        // Save, note, restore; then go on to the call with lr as the engine would have left it.
        uint32_t code[8] = {0xe92d500fu, 0xe3000000u | (step_count & 0xfffu), 0xe59fc00cu, 0xe12fff3cu, 0xe8bd500fu, 0xe59ff004u, (uint32_t)0, 0};
        code[6] = direct ? target : 0; code[7] = (uint32_t)(uintptr_t)step_note;
        code[5] = direct ? 0xe51ff004u : by_register ? 0xe12fff10u | (word & 15) : 0xe28ee004u;   // ldr pc, [pc, #-4] / bx rN / add lr, lr, #4
        if (loaded) code[6] = 0xe24ef004u;                                                        // sub pc, lr, #4
        if (to + sizeof(code) > so_mod.patch_base + so_mod.patch_size) { l_warn("RIO_STEPS no room after %u", step_count); return; }
        const uint32_t branch = 0xeb000000u | ((uint32_t)((int32_t)(to - (address + 8)) >> 2) & 0xffffffu);
        step_sites[step_count].at = at; step_sites[step_count].target = direct ? target - so_mod.text_base : 0; step_sites[step_count].range = k; ++step_count;
        so_mod.patch_head = to + sizeof(code);
        kuKernelCpuUnrestrictedMemcpy((void *)to, code, sizeof(code)); kuKernelFlushCaches((void *)to, sizeof(code));
        kuKernelCpuUnrestrictedMemcpy((void *)address, &branch, 4); kuKernelFlushCaches((void *)address, 4);
    }
    l_warn("RIO_STEPS sites=%u", step_count);
}
/* Called by vitaGL whenever it closes (0) or opens (1) a GPU scene. */
static struct { uint64_t us[2]; unsigned calls[2]; int width, height; } scene_steps[10];
static unsigned scene_at[2];
void gangstar_scene_step(unsigned step, unsigned us, int width, int height) {
    const unsigned i = scene_at[step]++; if (i >= 10) return;
    scene_steps[i].us[step] += us; ++scene_steps[i].calls[step];
    if (step == 1) { scene_steps[i].width = width; scene_steps[i].height = height; }
}
static void steps_report(unsigned frames) {
    for (unsigned i = 0; i < 10; ++i) if (scene_steps[i].calls[0] || scene_steps[i].calls[1])
        l_warn("RIO_SCENE order=%u size=%dx%d open_us=%u close_us=%u opened_x10=%u closed_x10=%u", i, scene_steps[i].width, scene_steps[i].height,
            (unsigned)(scene_steps[i].us[1] / frames), (unsigned)(scene_steps[i].us[0] / frames), scene_steps[i].calls[1] * 10 / frames, scene_steps[i].calls[0] * 10 / frames);
    memset(scene_steps, 0, sizeof(scene_steps));
    for (unsigned shown = 0; shown < 60; ++shown) {
        unsigned best = 0;
        for (unsigned i = 0; i < step_count; ++i) if (step_sites[i].us > step_sites[best].us) best = i;
        if (step_sites[best].us < (uint64_t)frames * 25) break;
        l_warn("RIO_STEP in=%s at=%x calls=%x us_per_frame=%u calls_per_frame_x10=%u", targets[step_sites[best].range].name, (unsigned)step_sites[best].at, (unsigned)step_sites[best].target,
            (unsigned)(step_sites[best].us / frames), step_sites[best].calls * 10 / frames);
        step_sites[best].us = 0;
    }
    for (unsigned i = 0; i < step_count; ++i) { step_sites[i].us = 0; step_sites[i].calls = 0; }
}
#endif
void gangstar_func_timing_install(void) {
#if GANGSTAR_FUNC_TIMING_ZOOM == 7 || GANGSTAR_FUNC_TIMING_ZOOM == 8
    steps_install();
#endif
    for (unsigned i = 0; i < N; ++i) {
        uintptr_t address = so_mod.text_base + targets[i].offset;
        uint32_t words[2], literals[2] = {0, 0}, code[6];
        memcpy(words, (void *)address, 8);
        for (unsigned k = 0; k < 2; ++k)
            if ((words[k] & 0xffff0000) == 0xe59f0000)
                literals[k] = *(const uint32_t *)(address + k * 4 + 8 + (words[k] & 0xfff));
        // Already replaced by one of the port's own hooks: time that hook.
        if (words[0] == 0xe51ff004) { original[i] = words[1]; hook_addr(address, hooks[i]); continue; }
        uintptr_t target = (so_mod.patch_head + 3) & ~(uintptr_t)3;
        if (!rio_startup_trampoline(code, address, words, literals) || target + sizeof(code) > so_mod.patch_base + so_mod.patch_size) {
            l_warn("RIO_FUNC_TIMING skip %s (prologue %08x %08x)", targets[i].name, (unsigned)words[0], (unsigned)words[1]);
            continue;
        }
        so_mod.patch_head = target + sizeof(code);
        kuKernelCpuUnrestrictedMemcpy((void *)target, code, sizeof(code));
        kuKernelFlushCaches((void *)target, sizeof(code));
        original[i] = target;
        hook_addr(address, hooks[i]);
    }
}
#if GANGSTAR_FUNC_TIMING_ZOOM == 4
#include <vitaGL.h>
extern void vglGetSelectiveVertexStats(unsigned *, unsigned *, uint64_t *) __attribute__((weak));
extern void vglGetIndexScanStats(uint64_t *, uint64_t *) __attribute__((weak));
static struct { uint64_t us; unsigned calls; } gl_stages[12];
uint64_t gangstar_render_stage_clock(void) { return sceKernelGetProcessTimeWide(); }
void gangstar_render_stage_end(unsigned stage, uint64_t began) {
    if (stage < 12) { gl_stages[stage].us += sceKernelGetProcessTimeWide() - began; ++gl_stages[stage].calls; }
}
uint64_t gangstar_vertex_copy_begin(void) { return sceKernelGetProcessTimeWide(); }
void gangstar_vertex_copy_end(uint64_t began) { gangstar_render_stage_end(11, began); }
#ifdef GANGSTAR_INDEX_SOURCES
/* Which index lists are drawn again from the same address, and whether they changed. */
#define LISTS 1024
static struct { const uint16_t *at; unsigned count; uint32_t hash; unsigned draws, changes; } lists[LISTS];
static unsigned lists_full;
void gangstar_index_source(const uint16_t *at, unsigned count) {
    uint32_t h = 2166136261u;
    for (unsigned i = 0; i < count; ++i) h = (h ^ at[i]) * 16777619u;
    for (unsigned k = 0, i = (((uintptr_t)at >> 4) * 2654435761u >> 16) % LISTS; k < 64; ++k, i = (i + 1) % LISTS) {
        if (lists[i].at && (lists[i].at != at || lists[i].count != count)) continue;
        if (!lists[i].at) { lists[i].at = at; lists[i].count = count; lists[i].hash = h; }
        ++lists[i].draws;
        if (lists[i].hash != h) { ++lists[i].changes; lists[i].hash = h; }
        return;
    }
    ++lists_full;
}
static void sources_report(unsigned frames) {
    uint64_t steady = 0, changing = 0, passing = 0; unsigned n = 0;
    for (unsigned i = 0; i < LISTS; ++i) if (lists[i].at) {
        const uint64_t all = (uint64_t)lists[i].draws * lists[i].count; ++n;
        if (lists[i].draws < frames / 4) passing += all; else if (lists[i].changes) changing += all; else steady += all;
    }
    l_warn("RIO_INDEX_SOURCES indices_per_frame steady=%u changing=%u passing=%u lists=%u full=%u", (unsigned)(steady / frames), (unsigned)(changing / frames), (unsigned)(passing / frames), n, lists_full);
    for (unsigned shown = 0; shown < 14; ++shown) {
        unsigned best = 0; uint64_t most = 0;
        for (unsigned i = 0; i < LISTS; ++i) if (lists[i].at && (uint64_t)lists[i].draws * lists[i].count > most) { most = (uint64_t)lists[i].draws * lists[i].count; best = i; }
        if (!most) break;
        l_warn("RIO_INDEX_LIST at=%x count=%u draws_x10=%u changes=%u", (unsigned)(uintptr_t)lists[best].at, lists[best].count, lists[best].draws * 10 / frames, lists[best].changes);
        lists[best].at = NULL;
    }
    memset(lists, 0, sizeof(lists)); lists_full = 0;
}
#endif
#ifdef GANGSTAR_VERTEX_SOURCES
/* Which vertices are copied again from the same address, whether they changed, and from which engine buffer. */
#define SPANS 1024
extern uintptr_t gangstar_static_stream_buffer(unsigned attribute);
static struct { uintptr_t at, buffer; uint32_t bytes, hash, kind, size; unsigned draws, changes; } spans[SPANS];
static unsigned spans_full;
void gangstar_vertex_source(uintptr_t at, uintptr_t end, unsigned attribute) {
    const uint32_t bytes = end - at; uint32_t h = 2166136261u;
    for (const uint8_t *p = (const uint8_t *)at; p + 4 <= (const uint8_t *)end; p += 4) { uint32_t w; memcpy(&w, p, 4); h = (h ^ w) * 16777619u; }
    const uintptr_t b = gangstar_static_stream_buffer(attribute);
    for (unsigned k = 0, i = ((at >> 2) * 2654435761u >> 16) % SPANS; k < 64; ++k, i = (i + 1) % SPANS) {
        if (spans[i].at && (spans[i].at != at || spans[i].bytes != bytes)) continue;
        if (!spans[i].at) { spans[i].at = at; spans[i].bytes = bytes; spans[i].hash = h; spans[i].buffer = b; if (b) { spans[i].kind = *(const uint32_t *)(b + 24); spans[i].size = *(const uint32_t *)(b + 12); } }
        ++spans[i].draws;
        if (spans[i].hash != h) { ++spans[i].changes; spans[i].hash = h; }
        return;
    }
    ++spans_full;
}
static void vertex_sources_report(unsigned frames) {
    uint64_t sum[3] = {0}; unsigned n[3] = {0};   // seen in under a quarter of the frames, changing, steady
    for (unsigned i = 0; i < SPANS; ++i) if (spans[i].at) {
        const unsigned c = spans[i].draws < frames / 4 ? 0 : spans[i].changes * 20 > spans[i].draws ? 1 : 2;
        sum[c] += (uint64_t)spans[i].draws * spans[i].bytes; ++n[c];
    }
    l_warn("RIO_VERTEX_SOURCES bytes_per_frame steady=%u (%u) changing=%u (%u) passing=%u (%u) full=%u", (unsigned)(sum[2] / frames), n[2], (unsigned)(sum[1] / frames), n[1], (unsigned)(sum[0] / frames), n[0], spans_full);
    for (unsigned shown = 0; shown < 24; ++shown) {
        unsigned best = 0; uint64_t most = 0;
        for (unsigned i = 0; i < SPANS; ++i) if (spans[i].at && (uint64_t)spans[i].draws * spans[i].bytes > most) { most = (uint64_t)spans[i].draws * spans[i].bytes; best = i; }
        if (!most) break;
        l_warn("RIO_VERTEX_SPAN at=%x bytes=%u draws_x10=%u changes=%u of=%u buffer=%x size=%u kind=%08x", (unsigned)spans[best].at, spans[best].bytes, spans[best].draws * 10 / frames, spans[best].changes, spans[best].draws, (unsigned)spans[best].buffer, spans[best].size, spans[best].kind);
        spans[best].at = 0;
    }
    memset(spans, 0, sizeof(spans)); spans_full = 0;
}
#endif
static void gl_report(unsigned frames) {
#ifdef GANGSTAR_VERTEX_SOURCES
    vertex_sources_report(frames);
#endif
#ifdef GANGSTAR_INDEX_SOURCES
    sources_report(frames);
#endif
    static const char *const names[12] = {"scene", "setup", "indices", "submit", "4 bindings", "5 streams", "6 program", "7 uniforms+streams",
        "8 textures", "9 index scan", "10 copy decision+copy", "11 vertex copy"};
    for (unsigned i = 0; i < 12; ++i) if (gl_stages[i].calls) {
        l_warn("RIO_FUNC_TIMING fn=GL %s us_per_frame=%u calls_per_frame_x10=%u", names[i], (unsigned)(gl_stages[i].us / frames), gl_stages[i].calls * 10 / frames);
        gl_stages[i].us = 0; gl_stages[i].calls = 0;
    }
    if (vglGetIndexScanStats) {   // 0 scans here means the indices were copied and measured in one pass
        uint64_t calls[2], elements[2]; vglGetIndexScanStats(calls, elements);
        l_warn("RIO_FUNC_TIMING_INDEX per_frame_x10 scans16=%u scans32=%u indices_per_scan=%u", (unsigned)(calls[0] * 10 / frames), (unsigned)(calls[1] * 10 / frames),
            calls[0] ? (unsigned)(elements[0] / calls[0]) : 0);
    }
    if (vglGetSelectiveVertexStats) {
        unsigned copied, direct; uint64_t bytes; vglGetSelectiveVertexStats(&copied, &direct, &bytes);
        l_warn("RIO_FUNC_TIMING_GL per_frame_x10 copied_draws=%u direct_draws=%u bytes_per_frame=%u", copied * 10 / frames, direct * 10 / frames, (unsigned)(bytes / frames));
    }
}
#endif
#if GANGSTAR_FUNC_TIMING_ZOOM == 5
// Where the rest of the frame went: before the game's step, in the buffer swap, and
// whether this build's own 5-second report was written at its start.
uint64_t rio_step_began; unsigned rio_frame_before, rio_frame_swap, rio_frame_after_report;
// Every frame over 40 ms, not only the window's worst: its costliest functions (inclusive).
#ifdef GANGSTAR_GL_QUEUE
extern void gangstar_glq_drain(void);
extern struct Waited { unsigned us, calls, longest; const char *by; uintptr_t at; unsigned copy_us, copy_kb; };
extern unsigned rio_inflate_frame_us;
extern struct Waited gangstar_glq_waited;
#endif
static void slow_frame(unsigned us) {
    static unsigned logged, frame, last;
    ++frame;
    if ((us < 40000 && rio_frame_before < 8000) || logged >= 80 || frame == last + 1) return;   // the log itself can slow the next frame
    ++logged; last = frame;
    char line[512]; int n = 0; unsigned below = ~0u;
    for (unsigned rank = 0; rank < 14 && n < (int)sizeof(line) - 64; ++rank) {
        unsigned best = N, most = 1000;
        for (unsigned i = 0; i < N; ++i) {
            const unsigned t = (unsigned)(spent[i] - frame_start[i]);
            if (t < below && t > most) { most = t; best = i; }
        }
        if (best == N) break;
        below = most;
        n += snprintf(line + n, sizeof(line) - (size_t)n, " %s=%u", targets[best].name, most);
    }
    extern unsigned rio_swap_frame_us, rio_swap_frame_bytes, rio_swap_frame_count;
#ifdef GANGSTAR_GL_QUEUE
    l_warn("RIO_SLOW_WAITS drain_us=%u drains=%u longest_us=%u by=%s at=%d card_us=%u card_reads=%u upload_copy_us=%u upload_kb=%u inflate_us=%u", gangstar_glq_waited.us, gangstar_glq_waited.calls,
        gangstar_glq_waited.longest, gangstar_glq_waited.by ? gangstar_glq_waited.by : "-", gangstar_glq_waited.at ? (int)(gangstar_glq_waited.at - (uintptr_t)gangstar_glq_drain) : 0, (unsigned)gangstar_wait_stats().us[6], gangstar_wait_stats().calls[6], gangstar_glq_waited.copy_us, gangstar_glq_waited.copy_kb, rio_inflate_frame_us);
#endif
    l_warn("RIO_SLOW_FRAME us=%u before=%u textures=%u/%u/%uk swap=%u report=%u%s", us, rio_frame_before, rio_swap_frame_us, rio_swap_frame_count,
        rio_swap_frame_bytes / 1024, rio_frame_swap, rio_frame_after_report, n ? line : "");
}
#endif
void gangstar_func_timing_frame(unsigned us) {   // once a frame, before any report
    const int worst = us > worst_frame_us;
    if (worst) worst_frame_us = us;
#if GANGSTAR_FUNC_TIMING_ZOOM == 5
    frame_waits(worst);
#endif
#if GANGSTAR_FUNC_TIMING_ZOOM == 5
    slow_frame(us);
#ifdef GANGSTAR_GL_QUEUE
    memset(&gangstar_glq_waited, 0, sizeof(gangstar_glq_waited)); rio_inflate_frame_us = 0;
#endif
#endif
#if GANGSTAR_FUNC_TIMING_ZOOM == 7 || GANGSTAR_FUNC_TIMING_ZOOM == 8
    for (unsigned k = 0; k < RANGES; ++k) step_last[k] = 0;   // the wait between two frames is nobody's
    scene_at[0] = scene_at[1] = 0;
#endif
    for (unsigned i = 0; i < N; ++i) {
        if (worst) in_worst[i] = (unsigned)(spent[i] - frame_start[i]);
        frame_start[i] = spent[i];
    }
}
void gangstar_func_timing_report(unsigned frames) {
    if (!frames) return;
#if GANGSTAR_FUNC_TIMING_ZOOM == 5
    waits_report();
#endif
#if GANGSTAR_FUNC_TIMING_ZOOM == 7 || GANGSTAR_FUNC_TIMING_ZOOM == 8
    steps_report(frames);
#endif
#if GANGSTAR_FUNC_TIMING_ZOOM == 4
    gl_report(frames);
#endif
    for (unsigned i = 0; i < N; ++i) if (original[i]) {
        l_warn("RIO_FUNC_TIMING fn=%s us_per_frame=%u calls_per_frame_x10=%u worst_frame_us=%u", targets[i].name,
            (unsigned)(spent[i] / frames), calls[i] * 10 / frames, in_worst[i]);
        spent[i] = 0; calls[i] = 0; frame_start[i] = 0; in_worst[i] = 0;
    }
    worst_frame_us = 0;
}
#endif
#if defined(GANGSTAR_FUNC_TIMING)
// For the freeze trace: the hooked function the game thread passed last, and whether it was leaving it.
#if GANGSTAR_FUNC_TIMING_ZOOM == 7 || GANGSTAR_FUNC_TIMING_ZOOM == 8
unsigned gangstar_func_timing_place(const char **name) { *name = "-"; return 0; }
#else
unsigned gangstar_func_timing_place(const char **name) { const unsigned place = last_place; *name = targets[place / 2].name; return place & 1; }
#endif
#endif
