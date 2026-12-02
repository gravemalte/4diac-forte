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
  IODeviceController::IODeviceController(CDeviceExecution &paDeviceExecution) :
      CExternalEventHandler(paDeviceExecution),
      mError(nullptr),
      mDelegate(nullptr),
      mState(EState::Initializing),
      mEndRequested(false) {
  }

  void IODeviceController::run() {
    if (mEndRequested) {
      // ended before the device was initialized, nothing to clean up
      return;
    }

    mError = init();

    if (!hasError()) {
      publishState(EState::Running);

      runLoop();

      if (hasError()) {
        publishState(EState::Failed);
      }
    } else {
      publishState(EState::Failed);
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

  void IODeviceController::publishState(const EState paState) {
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

  void IODeviceController::endThread() {
    mEndRequested = true;
    end();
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
