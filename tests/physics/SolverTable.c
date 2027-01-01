// This translation unit deliberately sees only the public C header.
#include "native/Solver.h"
#include <stddef.h>

const StudioSolver* invalidSolver(uint32_t abi,uint32_t layout){
    static const StudioSolver bad={STUDIO_SOLVER_ABI,sizeof(StudioSolver)-4u,STUDIO_SOLVER_LAYOUT};
    return abi==STUDIO_SOLVER_ABI&&layout==STUDIO_SOLVER_LAYOUT?&bad:0;
}
const StudioSolver* oldInputSolver(uint32_t abi,uint32_t layout){
    static const StudioSolver old={
        STUDIO_SOLVER_ABI,sizeof(StudioSolver),STUDIO_SOLVER_LAYOUT,sizeof(StudioSolverDevice),
        sizeof(StudioSolverConfig),offsetof(StudioSolverInput,topology),sizeof(StudioSolverState),sizeof(StudioSolverMetrics)
    };
    return abi==STUDIO_SOLVER_ABI&&layout==STUDIO_SOLVER_LAYOUT?&old:0;
}
const StudioSolver* incompleteSolver(uint32_t abi,uint32_t layout){
    static const StudioSolver truncated={
        STUDIO_SOLVER_ABI,sizeof(StudioSolver),STUDIO_SOLVER_LAYOUT,sizeof(StudioSolverDevice),
        sizeof(StudioSolverConfig),sizeof(StudioSolverInput),sizeof(StudioSolverState),sizeof(StudioSolverMetrics)
    };
    return abi==STUDIO_SOLVER_ABI&&layout==STUDIO_SOLVER_LAYOUT?&truncated:0;
}

// Exercise the real registration without any C++ object, SDK header or GPU.
// The only API exposed to this C caller is the function table itself.
static int operate(const StudioSolver* table,void* context) {
    StudioSolverDevice device = {0};
    StudioSolverConfig config = {0};
    StudioSolverFailure failure = {0};
    StudioSolverState state = {0};
    StudioSolverInput input = {0};
    StudioSolverMetrics stats = {0};
    StudioSolverLoad value = {0};
    StudioSolverReceipt receipt = {0};
    void* scene;
    int ok;
    config.backend = STUDIO_SOLVER_CPU;
    config.tableTop = 1.f;
    config.tableHalfExtent[0] = 1.f;
    config.tableHalfExtent[1] = 1.f;
    config.propStart[1] = 1.18f;
    config.propRadius = .055f;
    config.handStart[0] = -.22f;
    config.handStart[1] = 1.3f;
    config.handRadius = .045f;
    config.fixedDt = 1.f/120.f;
    config.frameSlots = 3;
    config.enableTable = config.enableProp = config.enableHand = 1;
    config.bodyStride = sizeof(StudioSolverBody)-1;
    if(table->create(context, &device, &config, &failure) ||
       failure.code != STUDIO_SOLVER_ARGUMENT || failure.text[0] == '\0')return 0;
    config.bodyStride = sizeof(StudioSolverBody);
    scene = table->create(context, &device, &config, &failure);
    if(!scene || failure.code)return 0;
    table->state(scene, &state);
    input.target[0] = config.handStart[0];
    input.target[1] = config.handStart[1];
    input.generation = state.generation;
    input.effectiveTick = 1;
    input.loadCount = 1;
    input.loads = &value;
    input.loadStride = sizeof(StudioSolverLoad)-1;
    input.driveStride = sizeof(StudioSolverDrive);
    input.reactionStride = sizeof(StudioSolverReaction);
    input.colliderStride = sizeof(StudioSolverCollider);
    input.receipt = &receipt;
    input.topology = state.topology;
    ok = state.tick == 0 && input.generation != 0 &&
         !table->step(scene, &input, &state, &failure) &&
         failure.code == STUDIO_SOLVER_ARGUMENT && failure.text[0] != '\0';
    input.loadStride = sizeof(StudioSolverLoad);
    --input.colliderStride;
    ok = ok && !table->step(scene, &input, &state, &failure) && failure.code == STUDIO_SOLVER_ARGUMENT;
    ++input.colliderStride;
    ok = ok && table->step(scene, &input, &state, &failure) && !failure.code &&
         state.tick == 1 && state.generation == input.generation && state.contacts.valid &&
         !state.gpu.buffer && state.topology == 1 && receipt.topology == 1 &&
         receipt.generation == state.generation && receipt.requestedTick == 1 &&
         receipt.appliedTick == 1 && receipt.feedbackTick == 1 && receipt.receivedNs &&
         receipt.receivedNs <= receipt.appliedNs && receipt.appliedNs <= receipt.feedbackNs;
    table->metrics(scene, &stats);
    ok = ok && stats.steps == 1 && stats.inputBatches == 1 &&
         stats.inputRows == 1 && stats.inputBytes == sizeof(StudioSolverLoad);
    table->destroy(scene);
    return ok;
}
int exerciseSolver(StudioSolverQuery query) {
    const StudioSolver* table;
    StudioSolverFailure failure = {0};
    void* context;
    int ok;
    if(!query || query(STUDIO_SOLVER_ABI+1, STUDIO_SOLVER_LAYOUT) ||
       query(STUDIO_SOLVER_ABI, STUDIO_SOLVER_LAYOUT+1) ||
       query(STUDIO_SOLVER_ABI, 0x53564C31u))return 0;
    table = query(STUDIO_SOLVER_ABI, STUDIO_SOLVER_LAYOUT);
    if(!table || table->size != sizeof(*table) || table->metricsSize != sizeof(StudioSolverMetrics))return 0;
    context = table->open(&failure);
    if(!context || failure.code)return 0;
    ok = operate(table, context);
    table->close(context);
    return ok;
}
