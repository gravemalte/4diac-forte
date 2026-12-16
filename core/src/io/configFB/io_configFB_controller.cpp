/*******************************************************************************
 * Copyright (c) 2017 - 2018 fortiss GmbH
 * This program and the accompanying materials are made available under the
 * terms of the Eclipse Public License 2.0 which is available at
 * http://www.eclipse.org/legal/epl-2.0.
 *
 * SPDX-License-Identifier: EPL-2.0
 *
 * Contributors:
 *   Johannes Messmer - initial API and implementation and/or initial documentation
 *   Jose Cabral - Cleaning of namespaces
 *   Malte Grave - Fixed the destructor cleanup phase, explicit lifecycle state machine
 *******************************************************************************/

#include <cstdint>

#include "forte/resource.h"
#include "forte/device.h"
#include "forte/timerha.h"
#include "forte/util/devlog.h"
#include "forte/io/configFB/io_configFB_controller.h"

namespace forte::io {
  const CIEC_WSTRING IOConfigFBController::scmInitializing("Waiting for initialization..");
  const CIEC_WSTRING IOConfigFBController::scmFailedToInit("Failed to initialize controller.");
  const CIEC_WSTRING IOConfigFBController::scmStartupInterrupted("Startup interrupted by a stop of the FB.");

  IOConfigFBController::IOConfigFBController(CFBContainer &paContainer,
                                             const SFBInterfaceSpec &paInterfaceSpec,
                                             const StringId paInstanceNameId,
                                             IODeviceController &paController) :
      IOConfigFBBase(paContainer, paInterfaceSpec, paInstanceNameId),
      mState(ConfigState::Stopped),
      mErrorCounter(0),
      mRestartDueTime(0),
      mRunningSince(0),
      mInitPending(false),
      mController(paController),
      mControllerStarted(false),
      mEventsDropped(false),
      mCatchUpPending(false) {
  }

  IOConfigFBController::~IOConfigFBController() = default;

  void IOConfigFBController::executeEvent(TEventID paEIID, CEventChainExecutionThread *const paECET) {
    if (cgExternalEventID == paEIID) {
      handleExternalEvent(paECET);
    } else if (scmEventINITID == paEIID) {
      if (QI()) {
        onInitPlus(paECET);
      } else {
        onInitMinus(paECET);
      }
    }
  }

  void IOConfigFBController::onInitPlus(CEventChainExecutionThread *const paECET) {
    switch (mState) {
      case ConfigState::Stopped:
        mErrorCounter = 0;
        if (!init(paECET)) {
          QO() = false_BOOL;
          sendOutputEvent(scmEventINITOID, paECET);
        }
        break;
      case ConfigState::WaitingToRestart:
        getTimer().unregisterTimedFB(this);
        mState = ConfigState::Stopped;
        mErrorCounter = 0;
        init(paECET);
        break;
      case ConfigState::Stopping:
      case ConfigState::Restarting:
        // the startup's INITO answers this INIT+
        mInitPending = true;
        break;
      case ConfigState::Starting:
      case ConfigState::Configuring:
        // the INITO of the running startup answers this INIT+
        break;
      case ConfigState::Running:
        // already initialized, confirm with the current state
        sendOutputEvent(scmEventINITOID, paECET);
        break;
    }
  }

  void IOConfigFBController::onInitMinus(CEventChainExecutionThread *const paECET) {
    mInitPending = false;
    mErrorCounter = 0;
    switch (mState) {
      case ConfigState::Starting:
      case ConfigState::Configuring:
      case ConfigState::Running: requestStop(paECET, ConfigState::Stopping); break;
      // the stop is already in progress, only a pending restart is cancelled
      case ConfigState::Restarting: mState = ConfigState::Stopping; break;
      case ConfigState::WaitingToRestart:
        getTimer().unregisterTimedFB(this);
        mState = ConfigState::Stopped;
        STATUS() = scmStopped;
        break;
      case ConfigState::Stopping:
      case ConfigState::Stopped: break;
    }
    QO() = false_BOOL;
    sendOutputEvent(scmEventINITOID, paECET);
  }

  void IOConfigFBController::handleExternalEvent(CEventChainExecutionThread *const paECET) {
    const bool catchUp = mCatchUpPending.exchange(false);
    const ConfigState stateBefore = mState;
    if (catchUp && (stateBefore == ConfigState::Restarting || stateBefore == ConfigState::Stopping)) {
      // the confirmation of an asynchronous stop may have been dropped, complete it as on deletion
      detachDependents();
      stopped(paECET);
    }
    if (mState == ConfigState::WaitingToRestart) {
      // wake-ups of the stopped device controller may arrive before the restart timer
      if (getTimer().getForteTime() >= mRestartDueTime) {
        restartTimerExpired(paECET);
      }
      return;
    }
    if (mControllerStarted) {
      onControllerStateChanged(paECET);
    }
    if (catchUp && stateBefore == ConfigState::Configuring && mState == ConfigState::Configuring) {
      // the confirmation of an asynchronous startup may have been dropped
      DEVLOG_WARNING("[IOConfigFBController] Startup was interrupted by a stop of the FB, restarting.\n");
      onError(paECET);
      STATUS() = scmStartupInterrupted;
    }
  }

  void IOConfigFBController::onExecutionStopped() {
    if (mState == ConfigState::Stopped) {
      // nothing can be dropped that would have to be caught up
      return;
    }
    // during a Stop of the resource the event queue is kept and processed on Start, nothing gets lost
    const CResource *resource = getResource();
    mEventsDropped = mEventsDropped || (resource != nullptr && resource->getState() == E_FBStates::Running);
  }

  void IOConfigFBController::onExecutionStarted() {
    if (!mEventsDropped) {
      return;
    }
    mEventsDropped = false;
    if (mState == ConfigState::Stopped) {
      return;
    }
    mCatchUpPending = true;
    startExternalEventChain();
  }

  void IOConfigFBController::onControllerStateChanged(CEventChainExecutionThread *const paECET) {
    switch (mController.getState()) {
      case IODeviceController::ControllerState::Initializing: break;
      case IODeviceController::ControllerState::Running:
        if (mState == ConfigState::Starting) {
          mState = ConfigState::Configuring;
          onStartup(paECET);
        }
        break;
      case IODeviceController::ControllerState::Failed:
        if (mState == ConfigState::Starting || mState == ConfigState::Configuring || mState == ConfigState::Running) {
          const bool startupFailed = (mState != ConfigState::Running);
          const uint_fast64_t elapsedTimeTicks = getTimer().getForteTime() - mRunningSince;

          if (!startupFailed && elapsedTimeTicks >= scmStableRunTime) {
            mErrorCounter = 0;
          }
          // copy the reason before the device controller is started again
          const CIEC_WSTRING reason =
              (mController.mError == nullptr) ? scmFailedToInit : CIEC_WSTRING(mController.mError);
          onError(paECET);
          STATUS() = reason;
          if (startupFailed) {
            DEVLOG_ERROR("[IOConfigFBController] Failed to initialize controller. Reason: %s\n", STATUS().getValue());
          } else {
            DEVLOG_ERROR("[IOConfigFBController] Runtime error. Reason: %s\n", STATUS().getValue());
          }
        }
        break;
    }
  }

  void IOConfigFBController::restartTimerExpired(CEventChainExecutionThread *const paECET) {
    if (mState != ConfigState::WaitingToRestart) {
      return;
    }
    mState = ConfigState::Stopped;
    if (!init(paECET)) {
      QO() = false_BOOL;
      sendOutputEvent(scmEventINITOID, paECET);
    }
  }

  void IOConfigFBController::onError(CEventChainExecutionThread *const paECET, bool paIsFatal) {
    mErrorCounter++;

    if (mErrorCounter < scmMaxErrors) {
      requestStop(paECET, ConfigState::Restarting);
      return;
    }

    QO() = false_BOOL;
    sendOutputEvent(scmEventINITOID, paECET);

    if (paIsFatal) {
      requestStop(paECET, ConfigState::Stopping);
    } else {
      // the device controller keeps running, reset the error counter for the next errors
      mErrorCounter = 0;
      mState = ConfigState::Running;
      mRunningSince = getTimer().getForteTime();
    }
  }

  bool IOConfigFBController::init(CEventChainExecutionThread *const paECET) {
    if (mState != ConfigState::Stopped) {
      DEVLOG_ERROR("[IOConfigFBController] IOConfigFBController has already been initialized or is still stopping.\n");
      return false;
    }

    mController.mDelegate = this;

    mState = ConfigState::Starting;
    STATUS() = scmInitializing;

    setConfig();

    setEventChainExecutor(paECET);
    mController.startThread();
    mControllerStarted = true;

    return true;
  }

  void IOConfigFBController::initHandle(IODeviceController::HandleDescriptor &paHandleDescriptor) {
    if (paHandleDescriptor.mId.empty()) {
      return;
    }
    mController.addHandle(paHandleDescriptor);
  }

  void IOConfigFBController::onStartup(CEventChainExecutionThread *const paECET) {
    started(paECET);
  }

  void IOConfigFBController::started(CEventChainExecutionThread *const paECET, const char *paError) {
    if (paError != nullptr) {
      STATUS() = CIEC_WSTRING(paError);
      DEVLOG_ERROR("[IOConfigFBController] Failed to start. Reason: %s\n", STATUS().getValue());
      onError(paECET, false);
      return;
    }

    mState = ConfigState::Running;
    mRunningSince = getTimer().getForteTime();

    QO() = true_BOOL;
    STATUS() = scmOK;
    sendOutputEvent(scmEventINITOID, paECET);
  }

  void IOConfigFBController::onStop(CEventChainExecutionThread *const paECET) {
    stopped(paECET);
  }

  void IOConfigFBController::requestStop(CEventChainExecutionThread *const paECET, const ConfigState paTarget) {
    mState = paTarget;
    onStop(paECET);
  }

  void IOConfigFBController::stopped(CEventChainExecutionThread *const paECET) {
    if (!mControllerStarted) {
      return;
    }

    mController.mDelegate = nullptr;
    mController.endThread();
    mControllerStarted = false;

    STATUS() = scmStopped;

    if (mInitPending) {
      // an INIT+ arrived while stopping, it replaces a pending restart
      mInitPending = false;
      mState = ConfigState::Stopped;
      mErrorCounter = 0;
      init(paECET);
    } else if (mState == ConfigState::Restarting) {
      startRestartTimer(paECET);
    } else {
      mState = ConfigState::Stopped;
    }
  }

  void IOConfigFBController::startRestartTimer(CEventChainExecutionThread *const paECET) {
    mState = ConfigState::WaitingToRestart;
    if (paECET != nullptr) {
      setEventChainExecutor(paECET);
    }
    // determined before registering, so the timer never fires before this tick
    mRestartDueTime = getTimer().getForteTime() + static_cast<uint_fast64_t>(mErrorCounter) * cgForteTicksPerSecond;
    CIEC_TIME delay;
    delay.setFromMilliSeconds(static_cast<CIEC_TIME::TValueType>(mErrorCounter) * 1000);
    getTimer().registerOneShotTimedFB(this, delay);
  }

  void IOConfigFBController::shutdownIO() {
    if (mState == ConfigState::WaitingToRestart) {
      getTimer().unregisterTimedFB(this);
    }

    mState = ConfigState::Stopping;
    mInitPending = false;
    detachDependents();
    stopped(nullptr);
    mState = ConfigState::Stopped;
    mErrorCounter = 0;
    mEventsDropped = false;
    mCatchUpPending = false;
  }
} // namespace forte::io
