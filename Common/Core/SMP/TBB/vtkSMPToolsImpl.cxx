// SPDX-FileCopyrightText: Copyright (c) Ken Martin, Will Schroeder, Bill Lorensen
// SPDX-License-Identifier: BSD-3-Clause

#include "SMP/Common/vtkSMPToolsImpl.h"
#include "SMP/TBB/vtkSMPToolsImpl.txx"
#include "vtkStringScanner.h"

#include <cstdlib> // For std::getenv()
#include <mutex>   // For std::mutex
#include <stack>   // For std::stack

#ifdef _MSC_VER
#pragma push_macro("__TBB_NO_IMPLICIT_LINKAGE")
#define __TBB_NO_IMPLICIT_LINKAGE 1
#endif

#include <tbb/task_arena.h> // For tbb:task_arena

#ifdef _MSC_VER
#pragma pop_macro("__TBB_NO_IMPLICIT_LINKAGE")
#endif

#if defined(_WIN32)
#include "vtkWindows.h" // For DllMain(), to detect process shutdown

namespace
{
// Set by DllMain() when the whole process is terminating, as opposed to this
// library merely being unloaded. See the destructor of
// vtkSMPToolsImplTBBInitialize below for why this distinction matters.
bool vtkSMPToolsTBBProcessIsExiting = false;
}

// On Windows, global/static destructors run at process exit only after
// ExitProcess() has already terminated every other thread, including TBB's
// worker threads. Tearing down the TBB task arena at that point blocks forever
// on TBB-internal state the killed workers left locked, hanging the process.
// Record process termination here (lpvReserved != nullptr) as opposed to a
// FreeLibrary() unload (lpvReserved == nullptr), so the arena teardown can be
// skipped during shutdown while still running normally on library unload. TBB
// itself makes the very same distinction in its own DllMain (oneTBB
// src/tbb/main.cpp).
extern "C" BOOL WINAPI DllMain(HINSTANCE, DWORD reason, LPVOID lpvReserved)
{
  if (reason == DLL_PROCESS_DETACH && lpvReserved != nullptr)
  {
    vtkSMPToolsTBBProcessIsExiting = true;
  }
  return TRUE;
}
#endif

namespace vtk
{
namespace detail
{
namespace smp
{
VTK_ABI_NAMESPACE_BEGIN

static tbb::task_arena* taskArena;
static std::mutex* vtkSMPToolsCS;
static std::stack<int>* threadIdStack;
static std::mutex* threadIdStackLock;
static int specifiedNumThreadsTBB; // Default initialized to zero

//------------------------------------------------------------------------------
// Must NOT be initialized. Default initialization to zero is necessary.
unsigned int vtkSMPToolsImplTBBInitializeCount;

//------------------------------------------------------------------------------
vtkSMPToolsImplTBBInitialize::vtkSMPToolsImplTBBInitialize()
{
  if (++vtkSMPToolsImplTBBInitializeCount == 1)
  {
    taskArena = new tbb::task_arena;
    vtkSMPToolsCS = new std::mutex;
    threadIdStack = new std::stack<int>;
    threadIdStackLock = new std::mutex;
  }
}

//------------------------------------------------------------------------------
vtkSMPToolsImplTBBInitialize::~vtkSMPToolsImplTBBInitialize()
{
  if (--vtkSMPToolsImplTBBInitializeCount == 0)
  {
#if defined(_WIN32)
    // Do not tear down the task arena while the process is shutting down (see
    // DllMain above). At that point ExitProcess() has already terminated TBB's
    // worker threads, so tbb::task_arena::~task_arena() -> terminate() would
    // block forever on TBB-internal state the killed workers left locked,
    // hanging process exit. The OS reclaims the memory anyway. On a normal
    // library unload the workers are still alive, so the arena is destroyed
    // normally.
    if (!vtkSMPToolsTBBProcessIsExiting)
#endif
    {
      delete taskArena;
      taskArena = nullptr;
    }

    delete vtkSMPToolsCS;
    vtkSMPToolsCS = nullptr;

    delete threadIdStack;
    threadIdStack = nullptr;

    delete threadIdStackLock;
    threadIdStackLock = nullptr;
  }
}

//------------------------------------------------------------------------------
template <>
vtkSMPToolsImpl<BackendType::TBB>::vtkSMPToolsImpl()
  : NestedActivated(true)
{
}

//------------------------------------------------------------------------------
template <>
void vtkSMPToolsImpl<BackendType::TBB>::Initialize(int numThreads)
{
  vtkSMPToolsCS->lock();

  if (numThreads == 0)
  {
    const char* vtkSmpNumThreads = std::getenv("VTK_SMP_MAX_THREADS");
    if (vtkSmpNumThreads)
    {
      VTK_FROM_CHARS_IF_ERROR_BREAK(vtkSmpNumThreads, numThreads);
    }
    else if (taskArena->is_active())
    {
      taskArena->terminate();
      specifiedNumThreadsTBB = 0;
    }
  }
  if (numThreads > 0 &&
    numThreads <= vtkSMPToolsImpl<BackendType::TBB>::GetEstimatedDefaultNumberOfThreads())
  {
    if (taskArena->is_active())
    {
      taskArena->terminate();
    }
    taskArena->initialize(numThreads);
    specifiedNumThreadsTBB = numThreads;
  }

  vtkSMPToolsCS->unlock();
}

//------------------------------------------------------------------------------
template <>
int vtkSMPToolsImpl<BackendType::TBB>::GetEstimatedNumberOfThreads()
{
  return specifiedNumThreadsTBB > 0
    ? specifiedNumThreadsTBB
    : vtkSMPToolsImpl<BackendType::TBB>::GetEstimatedDefaultNumberOfThreads();
}

//------------------------------------------------------------------------------
template <>
int vtkSMPToolsImpl<BackendType::TBB>::GetEstimatedDefaultNumberOfThreads()
{
  return taskArena->max_concurrency();
}

//------------------------------------------------------------------------------
template <>
bool vtkSMPToolsImpl<BackendType::TBB>::GetSingleThread()
{
  // Outside of a vtkSMPTools::For, the stack is empty and the caller is the only thread.
  return threadIdStack->empty() ||
    threadIdStack->top() == tbb::this_task_arena::current_thread_index();
}

//------------------------------------------------------------------------------
void vtkSMPToolsImplForTBB(vtkIdType first, vtkIdType last, vtkIdType grain,
  ExecuteFunctorPtrType functorExecuter, void* functor)
{
  threadIdStackLock->lock();
  threadIdStack->emplace(tbb::this_task_arena::current_thread_index());
  threadIdStackLock->unlock();

  if (taskArena->is_active())
  {
    taskArena->execute([&] { functorExecuter(functor, first, last, grain); });
  }
  else
  {
    functorExecuter(functor, first, last, grain);
  }

  threadIdStackLock->lock();
  threadIdStack->pop();
  threadIdStackLock->unlock();
}

VTK_ABI_NAMESPACE_END
} // namespace smp
} // namespace detail
} // namespace vtk
