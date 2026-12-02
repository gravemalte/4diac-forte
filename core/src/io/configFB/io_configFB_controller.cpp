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

#include "forte/resource.h"
#include "forte/device.h"
#include "forte/timerha.h"
#include "forte/util/devlog.h"
#include "forte/io/configFB/io_configFB_controller.h"

namespace forte::io {
  int IOConfigFBController::smMaxErrors = 5;

  const CIEC_WSTRING IOConfigFBController::scmOK("OK");
  const CIEC_WSTRING IOConfigFBController::scmInitializing("Waiting for initialization..");
  const CIEC_WSTRING IOConfigFBController::scmFailedToInit("Failed to initialize controller.");
  const CIEC_WSTRING IOConfigFBController::scmStopped("Stopped");

  IOConfigFBController::IOConfigFBController(CFBContainer &paContainer,
                                             const SFBInterfaceSpec &paInterfaceSpec,
                                             const StringId paInstanceNameId) :
      IOConfigFBBase(paContainer, paInterfaceSpec, paInstanceNameId),
      mState(EState::Stopped),
      mErrorCounter(0),
      mRestartDueTime(0) {
  }

  IOConfigFBController::~IOConfigFBController() = default;

  void IOConfigFBController::executeEvent(TEventID paEIID, CEventChainExecutionThread *const paECET) {
    if (cgExternalEventID == paEIID) {
      handleExternalEvent(paECET);
    } else if (scmEventINITID == paEIID) {
      if (QI()) {
        if (!init(paECET)) {
          QO() = false_BOOL;
          sendOutputEvent(scmEventINITOID, paECET);
        }
      } else {
        switch (mState) {
          case EState::Starting:
          case EState::Configuring:
          case EState::Running: requestStop(paECET, EState::Stopping); break;
          // the stop is already in progress, only a pending restart is cancelled
          case EState::Restarting: mState = EState::Stopping; break;
          case EState::WaitingToRestart:
            getTimer().unregisterTimedFB(this);
            mState = EState::Stopped;
            STATUS() = scmStopped;
            break;
          case EState::Stopping:
          case EState::Stopped: break;
        }
        QO() = false_BOOL;
        sendOutputEvent(scmEventINITOID, paECET);
      }
    }
  }

  void IOConfigFBController::handleExternalEvent(CEventChainExecutionThread *const paECET) {
    if (mState == EState::WaitingToRestart) {
      // wake-ups of the stopped device controller may arrive before the restart timer
      if (getTimer().getForteTime() >= mRestartDueTime) {
        restartTimerExpired(paECET);
      }
      return;
    }
    if (mController != nullptr) {
      onControllerStateChanged(paECET);
    }
  }

  void IOConfigFBController::onControllerStateChanged(CEventChainExecutionThread *const paECET) {
    switch (mController->getState()) {
      case IODeviceController::EState::Initializing: break;
      case IODeviceController::EState::Running:
        if (mState == EState::Starting) {
          mState = EState::Configuring;
          onStartup(paECET);
        }
        break;
      case IODeviceController::EState::Failed:
        if (mState == EState::Starting || mState == EState::Configuring || mState == EState::Running) {
          const bool startupFailed = (mState != EState::Running);
          // copy the reason before the device controller is deleted
          const CIEC_WSTRING reason =
              (mController->mError == nullptr) ? scmFailedToInit : CIEC_WSTRING(mController->mError);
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
    if (mState != EState::WaitingToRestart) {
      return;
    }
    mState = EState::Stopped;
    if (!init(paECET)) {
      QO() = false_BOOL;
      sendOutputEvent(scmEventINITOID, paECET);
    }
  }

  void IOConfigFBController::onError(CEventChainExecutionThread *const paECET, bool paIsFatal) {
    mErrorCounter++;

    if (mErrorCounter < smMaxErrors) {
      requestStop(paECET, EState::Restarting);
      return;
    }

    QO() = false_BOOL;
    sendOutputEvent(scmEventINITOID, paECET);

    if (paIsFatal) {
      requestStop(paECET, EState::Stopping);
    } else {
      // the device controller keeps running, reset the error counter for the next errors
      mErrorCounter = 0;
      mState = EState::Running;
    }
  }

  bool IOConfigFBController::init(CEventChainExecutionThread *const paECET) {
    if (mState != EState::Stopped) {
      DEVLOG_ERROR("[IOConfigFBController] IOConfigFBController has already been initialized or is still stopping.\n");
      return false;
    }

    mController.reset(createDeviceController(getDevice()->getDeviceExecution()));
    if (mController == nullptr) {
      DEVLOG_ERROR("[IOConfigFBController] Failed to create controller.\n");
      return false;
    }

    mController->mDelegate = this;

    mState = EState::Starting;
    STATUS() = scmInitializing;

    setConfig();

    setEventChainExecutor(paECET);
    mController->start();

    return true;
  }

  void IOConfigFBController::initHandle(IODeviceController::HandleDescriptor &paHandleDescriptor) {
    if (paHandleDescriptor.mId.empty()) {
      return;
    }
    mController->addHandle(paHandleDescriptor);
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

    mErrorCounter = 0;
    mState = EState::Running;

    QO() = true_BOOL;
    STATUS() = scmOK;
    sendOutputEvent(scmEventINITOID, paECET);
  }

  void IOConfigFBController::onStop(CEventChainExecutionThread *const paECET) {
    stopped(paECET);
  }

  void IOConfigFBController::requestStop(CEventChainExecutionThread *const paECET, const EState paTarget) {
    mState = paTarget;
    onStop(paECET);
  }

  void IOConfigFBController::stopped(CEventChainExecutionThread *const paECET) {
    if (mController == nullptr) {
      return;
    }
    mController->mDelegate = nullptr;
    // always end the thread, also if it has just been started and is not running yet
    mController->endThread();
    mController.reset();

    STATUS() = scmStopped;

    if (mState == EState::Restarting) {
      startRestartTimer(paECET);
    } else {
      mState = EState::Stopped;
    }
  }

  void IOConfigFBController::startRestartTimer(CEventChainExecutionThread *const paECET) {
    mState = EState::WaitingToRestart;
    if (paECET != nullptr) {
      setEventChainExecutor(paECET);
    }
    // determined before registering, so the timer never fires before this tick
    mRestartDueTime = getTimer().getForteTime() + static_cast<uint_fast64_t>(mErrorCounter) * cgForteTicksPerSecond;
    CIEC_TIME delay;
    delay.setFromMilliSeconds(static_cast<CIEC_TIME::TValueType>(mErrorCounter) * 1000);
    getTimer().registerOneShotTimedFB(this, delay);
  }

  void IOConfigFBController::deinitialize() {
    // no timer entry may outlive the fb, unregistering an fb without a timer entry has no effect
    getTimer().unregisterTimedFB(this);
    mState = EState::Stopping;
    stopped(nullptr);
    mState = EState::Stopped;
    IOConfigFBBase::deinitialize();
  }
} // namespace forte::io
