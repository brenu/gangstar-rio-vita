/* Diagnostic (GANGSTAR_FUNC_TIMING): release-build inclusive cost of chosen
 * engine functions, logged per frame with the release fps line. Outermost
 * calls only; nested calls of the same function are not double counted. */
#if defined(GANGSTAR_FUNC_TIMING) && defined(__vita__)
#include "gangstar_startup_trampoline.h"
#include "utils/logger.h"
#include <kubridge.h>
#include <so_util/so_util.h>
#include <psp2/kernel/processmgr.h>
#include <string.h>
extern so_module so_mod;

typedef struct { uint32_t offset; const char *name; } Target;
static const Target targets[] = {
#if GANGSTAR_FUNC_TIMING_ZOOM == 3   // physics step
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
#elif !defined(GANGSTAR_FUNC_TIMING_ZOOM)
    {0x3ab008, "GS3DStuff::update"},
    {0x56afb8, "Character::Update"},
    {0x44e200, "AIController::update"},
    {0x4e0208, "Car::UpdatePhysic"},
    {0x621854, "Vehicle::Update"},
    {0x67a464, "AnimationTraversal"},
    {0x7bfe88, "SoftwareSkin::skin"},
    {0x7bf050, "HardwareSkin::skin"},
    {0x818258, "MorphingMesh::morph"},
    {0x4ce064, "CharacterAnimator::updateAnimation"},
    {0x3d8750, "SetHeightAttributes"},
    {0x3e0a88, "UpdateStaticCollisions"},
    {0x816730, "ModularMesh::prepare"},
    {0x885118, "GLDriver::drawImpl"},
    {0x473118, "SkyBox::render"},
    {0x7fb430, "Pose::computeValuesEx"},
    {0x7fc778, "Pose::applyValuesEx"},
    {0x7fbbbc, "Pose::computeNoHandlingEx"},
    {0x7fd7f8, "Pose::computeHandling"},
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
    {0x66ef2c, "SceneManager::drawAll"},
    {0x66d7c0, "SceneManager::registerNodes"},
    {0x66e2c8, "SceneManager::renderLists"},
    {0x66e8e0, "SceneManager::renderListsCompile"},
    {0x541c34, "SoundManager::update"},
    {0x3b845c, "UpdateWaterShaders"},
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
#define HOOKS 41
static uintptr_t original[HOOKS];
static uint64_t spent[HOOKS]; static unsigned calls[HOOKS], depth[HOOKS];

typedef uint64_t (*Fn)(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);
#define HOOK(i) static uint64_t h##i(uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint32_t e, uint32_t f, uint32_t g, uint32_t h) { \
    if (depth[i]) return ((Fn)original[i])(a, b, c, d, e, f, g, h); \
    uint64_t t = sceKernelGetProcessTimeWide(); ++depth[i]; \
    uint64_t r = ((Fn)original[i])(a, b, c, d, e, f, g, h); \
    --depth[i]; spent[i] += sceKernelGetProcessTimeWide() - t; ++calls[i]; return r; }
HOOK(0) HOOK(1) HOOK(2) HOOK(3) HOOK(4) HOOK(5) HOOK(6) HOOK(7) HOOK(8) HOOK(9)
HOOK(10) HOOK(11) HOOK(12) HOOK(13) HOOK(14) HOOK(15) HOOK(16) HOOK(17) HOOK(18) HOOK(19)
HOOK(20) HOOK(21) HOOK(22) HOOK(23) HOOK(24) HOOK(25) HOOK(26) HOOK(27) HOOK(28) HOOK(29)
HOOK(30) HOOK(31) HOOK(32) HOOK(33) HOOK(34) HOOK(35) HOOK(36) HOOK(37) HOOK(38) HOOK(39)
HOOK(40)
static const uintptr_t hooks[] = {
    (uintptr_t)h0, (uintptr_t)h1, (uintptr_t)h2, (uintptr_t)h3, (uintptr_t)h4, (uintptr_t)h5,
    (uintptr_t)h6, (uintptr_t)h7, (uintptr_t)h8, (uintptr_t)h9, (uintptr_t)h10, (uintptr_t)h11,
    (uintptr_t)h12, (uintptr_t)h13, (uintptr_t)h14, (uintptr_t)h15, (uintptr_t)h16, (uintptr_t)h17,
    (uintptr_t)h18, (uintptr_t)h19, (uintptr_t)h20, (uintptr_t)h21, (uintptr_t)h22, (uintptr_t)h23,
    (uintptr_t)h24, (uintptr_t)h25, (uintptr_t)h26, (uintptr_t)h27, (uintptr_t)h28, (uintptr_t)h29,
    (uintptr_t)h30, (uintptr_t)h31, (uintptr_t)h32, (uintptr_t)h33, (uintptr_t)h34, (uintptr_t)h35,
    (uintptr_t)h36, (uintptr_t)h37, (uintptr_t)h38, (uintptr_t)h39, (uintptr_t)h40,
};
_Static_assert(sizeof(hooks) / sizeof(hooks[0]) >= N, "one hook per target");

void gangstar_func_timing_install(void) {
    for (unsigned i = 0; i < N; ++i) {
        uintptr_t address = so_mod.text_base + targets[i].offset;
        uint32_t words[2], literals[2] = {0, 0}, code[6];
        memcpy(words, (void *)address, 8);
        for (unsigned k = 0; k < 2; ++k)
            if ((words[k] & 0xffff0000) == 0xe59f0000)
                literals[k] = *(const uint32_t *)(address + k * 4 + 8 + (words[k] & 0xfff));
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
void gangstar_func_timing_report(unsigned frames) {
    if (!frames) return;
    for (unsigned i = 0; i < N; ++i) if (original[i]) {
        l_warn("RIO_FUNC_TIMING fn=%s us_per_frame=%u calls_per_frame_x10=%u", targets[i].name, (unsigned)(spent[i] / frames),
            calls[i] * 10 / frames);
        spent[i] = 0; calls[i] = 0;
    }
}
#endif
