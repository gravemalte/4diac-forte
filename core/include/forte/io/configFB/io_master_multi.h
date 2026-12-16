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

#include <string_view>
#include <vector>

#include "forte/arch/forte_sync.h"
#include "forte/io/configFB/io_configFB_controller.h"
#include "forte/io/configFB/io_adapter_multi.h"
#include "forte/io/device/io_controller_multi.h"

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
      //! @param paController Device controller of this fb, see IOConfigFBController
      IOConfigFBMultiMaster(CFBContainer &paContainer,
                            const SFBInterfaceSpec &paInterfaceSpec,
                            const StringId paInstanceNameId,
                            IODeviceMultiController &paController);

      ~IOConfigFBMultiMaster() override;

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

      /*! Process-wide list of live multi masters. It is allocated on the heap and never destroyed,
       *  because masters can still be destroyed during static destruction at exit. */
      static std::vector<IOConfigFBMultiMaster *> *const smInstances;

      /*! Guards #smInstances and #smInstancesIncrement. It is allocated on the heap and never
       *  destroyed for the same reason as #smInstances. */
      static arch::CSyncObject *const smInstancesSync;

      static TForteUInt16 smInstancesIncrement;

      TForteUInt16 mId;

      static constexpr std::string_view scmFailedToInitSlaves{
          "Failed to initialize slaves. Check if the configuration matches the hardware setup."};
  };

} // namespace forte::io
