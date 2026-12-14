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
 *   Malte Grave - Tracking of attached slaves and cleanup on deletion
 *******************************************************************************/

#include "forte/io/configFB/io_master_multi.h"
#include "forte/util/criticalregion.h"

#include <algorithm>

#include "forte/io/configFB/io_slave_multi.h"

namespace forte::io {
  const char *const IOConfigFBMultiMaster::scmFailedToInitSlaves =
      "Failed to initialize slaves. Check if the configuration matches the hardware setup.";

  std::vector<IOConfigFBMultiMaster *> *const IOConfigFBMultiMaster::smInstances =
      new std::vector<IOConfigFBMultiMaster *>();
  arch::CSyncObject *const IOConfigFBMultiMaster::smInstancesSync = new arch::CSyncObject();
  TForteUInt16 IOConfigFBMultiMaster::smInstancesIncrement = 0;

  IOConfigFBMultiMaster::IOConfigFBMultiMaster(CFBContainer &paContainer,
                                               const SFBInterfaceSpec &paInterfaceSpec,
                                               const StringId paInstanceNameId,
                                               IODeviceMultiController &paController) :
      IOConfigFBController(paContainer, paInterfaceSpec, paInstanceNameId, paController),
      mSlaveChainStarted(false) {
    util::CCriticalRegion criticalRegion(*smInstancesSync);
    mId = smInstancesIncrement++;
    smInstances->push_back(this);
  }

  IOConfigFBMultiMaster::~IOConfigFBMultiMaster() {
    util::CCriticalRegion criticalRegion(*smInstancesSync);
    std::erase(*smInstances, this);
  }

  IOConfigFBMultiMaster *IOConfigFBMultiMaster::getMasterById(TForteUInt16 paId) {
    util::CCriticalRegion criticalRegion(*smInstancesSync);
    auto it = std::find_if(smInstances->begin(), smInstances->end(),
                           [paId](const IOConfigFBMultiMaster *obj) { return obj->mId == paId; });
    return (it != smInstances->end()) ? *it : nullptr;
  }

  void IOConfigFBMultiMaster::onStartup(CEventChainExecutionThread *const paECET) {
    if (nullptr == BusAdapterOut().getPeer()) {
      return IOConfigFBController::onStartup(paECET);
    }

    mSlaveChainStarted = true;
    BusAdapterOut().var_MasterId = CIEC_UINT(mId);
    BusAdapterOut().var_Index = 0_UINT;
    BusAdapterOut().var_QI = true_BOOL;
    sendAdapterEvent(BusAdapterOut(), IOConfigFBMultiAdapter::scmEventINITID, paECET);
  }

  void IOConfigFBMultiMaster::onStop(CEventChainExecutionThread *const paECET) {
    if (!mSlaveChainStarted || BusAdapterOut().getPeer() == nullptr) {
      // the slaves have not been started in this session, so there is nothing to stop in them
      return IOConfigFBController::onStop(paECET);
    }

    BusAdapterOut().var_QI = false_BOOL;
    sendAdapterEvent(BusAdapterOut(), IOConfigFBMultiAdapter::scmEventINITID, paECET);
  }

  void IOConfigFBMultiMaster::executeEvent(TEventID paEIID, CEventChainExecutionThread *const paECET) {
    IOConfigFBController::executeEvent(paEIID, paECET);

    if (BusAdapterOut().INITO() == paEIID) {
      QO() = BusAdapterOut().var_QO;

      if (BusAdapterOut().var_QI == true) {
        // a confirmation arriving after a stop has been requested must not finish the startup
        if (getState() == ConfigState::Configuring) {
          if (BusAdapterOut().var_QO == true) {
            IOConfigFBController::onStartup(paECET);
          } else {
            started(paECET, scmFailedToInitSlaves);
          }
        }
      } else {
        mSlaveChainStarted = false;
        IOConfigFBController::onStop(paECET);
      }
    }
  }

  void IOConfigFBMultiMaster::detachDependents() {
    // detach the slaves while the device controller still exists, so they can remove their device handlers
    for (IOConfigFBMultiSlave *slave : std::vector<IOConfigFBMultiSlave *>(mSlaves)) {
      slave->detachFromMaster();
    }
    mSlaves.clear();
    mSlaveChainStarted = false;
    // the master stays in the master list: after a Kill it can be initialized again, the destructor removes it
  }

  void IOConfigFBMultiMaster::attachSlave(IOConfigFBMultiSlave &paSlave) {
    if (std::find(mSlaves.begin(), mSlaves.end(), &paSlave) == mSlaves.end()) {
      mSlaves.push_back(&paSlave);
    }
  }

  void IOConfigFBMultiMaster::detachSlave(IOConfigFBMultiSlave &paSlave) {
    std::erase(mSlaves, &paSlave);
  }
} // namespace forte::io
