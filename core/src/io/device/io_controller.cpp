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
 *   Malte Grave      - one restartable controller per configuration fb
 *******************************************************************************/

#include "forte/io/device/io_controller.h"
#include "forte/io/mapper/io_observer.h"
#include "forte/io/configFB/io_configFB_controller.h"
#include "forte/util/criticalregion.h"

namespace forte::io {
  namespace {
    constexpr std::string_view scmRunLoopEndedUnexpectedly{"Run loop ended unexpectedly"};
  } // namespace

  IODeviceController::IODeviceController() :
      mDelegate(nullptr),
      mState(ControllerState::Initializing),
      mInitCalled(false) {
  }

  void IODeviceController::startThread() {
    mError.clear();
    mState = ControllerState::Initializing;
    start();
  }

  void IODeviceController::endThread() {
    // end() waits for the run, so nothing of the run uses the resources anymore
    end();
    if (mInitCalled) {
      mInitCalled = false;
      dropHandles();
      deInit();
    }
  }

  void IODeviceController::run() {
    if (!isAlive()) {
      // ended before the thread got scheduled, nothing to clean up
      return;
    }

    mInitCalled = true;
    if (const char *const error = init(); error != nullptr) {
      mError = error;
    }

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
    // the resources of the run are released by endThread(), after the attached fbs have been stopped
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
    paObserver.onIndication();
  }

  void IODeviceController::handleChangeEvent(IOHandle *) {
    // EMPTY - Override
  }

  bool IODeviceController::hasError() const {
    return !mError.empty();
  }

  void IODeviceController::publishState(const ControllerState paState) {
    mState = paState;
    if (IOConfigFBController *delegate = mDelegate; delegate != nullptr) {
      delegate->startExternalEventChain();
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
