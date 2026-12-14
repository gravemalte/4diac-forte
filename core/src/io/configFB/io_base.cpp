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
 *   Malte Grave - Common lifecycle and cleanup routine for all IO configuration FBs
 *******************************************************************************/

#include "forte/io/configFB/io_base.h"
#include "forte/device.h"

namespace forte::io {
  const CIEC_WSTRING IOConfigFBBase::scmOK("OK");
  const CIEC_WSTRING IOConfigFBBase::scmStopped("Stopped");

  IOConfigFBBase::IOConfigFBBase(CFBContainer &paContainer,
                                 const SFBInterfaceSpec &paInterfaceSpec,
                                 const StringId paInstanceNameId) :
      CEventSourceFB(paContainer, paInterfaceSpec, paInstanceNameId) {
  }

  IOConfigFBBase::~IOConfigFBBase() = default;

  void IOConfigFBBase::deinitialize() {
    shutdownIO();
    onDeinitialize();
    CEventSourceFB::deinitialize();
  }

  void IOConfigFBBase::startExternalEventChain() {
    getDevice()->getDeviceExecution().startNewEventChain(this);
  }

  EMGMResponse IOConfigFBBase::changeExecutionState(const EMGMCommandType paCommand) {
    const EMGMResponse response = CEventSourceFB::changeExecutionState(paCommand);
    if (paCommand == EMGMCommandType::Kill && (response == EMGMResponse::Ready || getState() == E_FBStates::Stopped)) {
      shutdownIO();
      QO() = false_BOOL;
      STATUS() = scmStopped;
      return response;
    }
    if (response != EMGMResponse::Ready) {
      return response;
    }
    switch (paCommand) {
      case EMGMCommandType::Stop: onExecutionStopped(); break;
      case EMGMCommandType::Start: onExecutionStarted(); break;
      case EMGMCommandType::Reset:
        shutdownIO();
        setInitialValues();
        break;
      default: break;
    }
    return response;
  }
} // namespace forte::io
