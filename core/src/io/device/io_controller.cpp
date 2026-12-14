/*******************************************************************************
 * Copyright (c) 2017 fortiss GmbH, Johannes Kepler University Linz
 *
 * This program and the accompanying materials are made available under the
 * terms of the Eclipse Public License 2.0 which is available at
 * http://www.eclipse.org/legal/epl-2.0.
 *
 * SPDX-License-Identifier: EPL-2.0
 *
 * Contributors:
 *   Johannes Messmer - initial API and implementation and/or initial documentation
 *   Jose Cabral      - Cleaning of namespaces
 *   Malte Grave, Alois Zoitl - reworked to allow multiple reading observers per
 *                      handle
 *******************************************************************************/

#include "forte/io/device/io_controller.h"
#include "forte/io/processinterfacefb.h"
#include "forte/io/configFB/io_configFB_controller.h"
#include "forte/util/criticalregion.h"

namespace forte::io {
  namespace {
    const char *const scmRunLoopEndedUnexpectedly = "Run loop ended unexpectedly";
  } // namespace

  IODeviceController::IODeviceController(CDeviceExecution &paDeviceExecution) :
      CExternalEventHandler(paDeviceExecution),
      mError(nullptr),
      mDelegate(nullptr),
      mState(ControllerState::Initializing) {
  }

  void IODeviceController::run() {
    if (!isAlive()) {
      // ended before the thread got scheduled, nothing to clean up
      return;
    }

    mError = init();

    if (!hasError()) {
      publishState(ControllerState::Running);

      runLoop();

      if (!hasError() && isAlive()) {
        // the run loop must only return when the thread is ended or on an error, otherwise no IO happens anymore
        mError = scmRunLoopEndedUnexpectedly;
      }
      if (hasError()) {
        publishState(ControllerState::Failed);
      }
    } else {
      publishState(ControllerState::Failed);
    }

    dropHandles();
    deInit();

    // Do not return before the configuration fb ends the thread: a thread which returned on its own clears its
    // handle in CThreadBase::runThread before it signals the join, so a concurrent end() could skip the join and the
    // controller would be deleted while the thread still uses it.
    while (isAlive()) {
      sleepThread(10);
    }
  }

  void IODeviceController::addHandle(HandleDescriptor &paHandleDescriptor) {
    std::unique_ptr<IOHandle> handle = std::unique_ptr<IOHandle>(createIOHandle(paHandleDescriptor));

    if (!handle) {
      DEVLOG_WARNING("[IODeviceController] Failed to initialize handle '%s'. Check initHandle method.\n",
                     paHandleDescriptor.mId.c_str());
      return;
    }
    addHandle(paHandleDescriptor.mId, std::move(handle));
  }

  void IODeviceController::addHandle(std::string const &paId, std::unique_ptr<IOHandle> paHandle) {
    switch (paHandle->getDirection()) {
      case IOMapper::In: addHandle(mInputHandles, paId, std::move(paHandle)); break;
      case IOMapper::Out: addHandle(mOutputHandles, paId, std::move(paHandle)); break;
      default: break;
    }
  }

  void IODeviceController::fireIndicationEvent(IOObserver &paObserver) {
    startNewEventChain(static_cast<CProcessInterfaceFB *>(&paObserver));
  }

  void IODeviceController::handleChangeEvent(IOHandle *) {
    // EMPTY - Override
  }

  bool IODeviceController::hasError() const {
    return mError != nullptr;
  }

  void IODeviceController::publishState(const ControllerState paState) {
    mState = paState;
    if (IOConfigFBController *delegate = mDelegate; delegate != nullptr) {
      startNewEventChain(delegate);
    }
  }

  void IODeviceController::checkForInputChanges() {
    util::CCriticalRegion criticalRegion(mHandleMutex);

    // Iterate over input handles and check for changes
    for (auto &inputHandle : mInputHandles) {
      if (inputHandle->hasObserver() && !isHandleValueEqual(*inputHandle)) {
        // Inform Process Interface about change
        inputHandle->onChange();
      }
    }
  }

  void IODeviceController::dropHandles() {
    util::CCriticalRegion criticalRegion(mHandleMutex);

    IOMapper &mapper = IOMapper::getInstance();

    for (auto &inputHandle : mInputHandles) {
      mapper.deregisterHandle(*inputHandle);
    }

    for (auto &outputHandle : mOutputHandles) {
      mapper.deregisterHandle(*outputHandle);
    }

    mInputHandles.clear();
    mOutputHandles.clear();
  }

  bool IODeviceController::isHandleValueEqual(IOHandle &) {
    return true;
  }

  void IODeviceController::addHandle(THandleList &paList, std::string const &paId, std::unique_ptr<IOHandle> paHandle) {
    if (!paId.empty() && IOMapper::getInstance().registerHandle(paId, *paHandle)) {
      util::CCriticalRegion criticalRegion(mHandleMutex);
      paList.push_back(std::move(paHandle));
    }
  }
} // namespace forte::io
