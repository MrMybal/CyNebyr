#pragma once

// CyNebyr umbrella header (CyNebyr::Core public API).

#include "cynebyr/core/Cpu.h"
#include "cynebyr/core/FrameAllocator.h"
#include "cynebyr/core/Hash.h"
#include "cynebyr/core/JobSystem.h"
#include "cynebyr/core/SharedArray.h"
#include "cynebyr/core/Status.h"
#include "cynebyr/core/Types.h"
#include "cynebyr/core/Version.h"

#include "cynebyr/shared/GpuCommon.h"
#include "cynebyr/shared/GpuEmitterDesc.h"
#include "cynebyr/shared/GpuEventDesc.h"
#include "cynebyr/shared/GpuFluidDesc.h"

#include "cynebyr/graph/AttributeLayout.h"
#include "cynebyr/graph/CurvesAndNoise.h"
#include "cynebyr/graph/VfxEmitter.h"
#include "cynebyr/graph/VfxLimits.h"
#include "cynebyr/graph/VfxModules.h"
#include "cynebyr/graph/VfxSystem.h"

#include "cynebyr/cpu/CpuParticleSim.h"
#include "cynebyr/cpu/CpuRibbonBuilder.h"
#include "cynebyr/cpu/EventSink.h"
#include "cynebyr/cpu/PhysicsCollisionHook.h"

#include "cynebyr/fluid/CpuFluidSim.h"
#include "cynebyr/fluid/FluidGridDesc.h"

#include "cynebyr/compiler/GraphValidator.h"
#include "cynebyr/compiler/SlangCodegen.h"

#include "cynebyr/runtime/AssetCodec.h"
#include "cynebyr/runtime/EventReadback.h"
#include "cynebyr/runtime/VfxWorld.h"
