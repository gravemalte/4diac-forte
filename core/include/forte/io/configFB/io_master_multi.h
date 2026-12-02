/*******************************************************************************
 * Copyright (c) 2017 fortiss GmbH
 *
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

#pragma once

#include <vector>

#include "forte/io/configFB/io_configFB_controller.h"
#include "forte/io/configFB/io_adapter_multi.h"

namespace forte::io {

  class IOConfigFBMultiSlave;

  /*! @brief Controller configuration fb with a chain of slave configuration fbs attached to its bus adapter
   *
   * The slaves are started and stopped through the bus adapter (INIT+ / INIT- protocol). A slave attaches to its
   * master when it has been initialized and detaches when it is stopped or deleted. When the master is deleted, it
   * detaches all attached slaves before its device controller is stopped.
   */
  class IOConfigFBMultiMaster : public IOConfigFBController {
      friend class IOConfigFBMultiSlave;

    public:
      IOConfigFBMultiMaster(CFBContainer &paContainer,
                            const SFBInterfaceSpec &paInterfaceSpec,
                            const StringId paInstanceNameId);

      static IOConfigFBMultiMaster *getMasterById(TForteUInt16 paId);

      using IOConfigFBController::initHandle;

    protected:
      IOConfigFBMultiAdapter &BusAdapterOut() {
        return (*static_cast<IOConfigFBMultiAdapter *>(getPlugPinUnchecked(0)->getAdapterBlock()));
      }

      void onStartup(CEventChainExecutionThread *const paECET) override;

      void onStop(CEventChainExecutionThread *const paECET) override;

      void executeEvent(TEventID paEIID, CEventChainExecutionThread *const paECET) override;

    private:
      void detachDependents() final;

      void attachSlave(IOConfigFBMultiSlave &paSlave);
      void detachSlave(IOConfigFBMultiSlave &paSlave);

      //! Slaves which are initialized with the device controller of this master
      std::vector<IOConfigFBMultiSlave *> mSlaves;

      //! True from sending INIT+ to the slaves until they confirmed INIT-. Only then the stop has to pass the slaves.
      bool mSlaveChainStarted;

      static std::vector<IOConfigFBMultiMaster *> mInstances;

      static TForteUInt16 mInstancesIncrement;

      TForteUInt16 mId;

      static const char *const scmFailedToInitSlaves;
  };

} // namespace forte::io
