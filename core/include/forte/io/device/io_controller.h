/*******************************************************************************
 * Copyright (c) 2017 fortiss GmbH, Johannes Kepler Universität Linz
 *
 * This program and the accompanying materials are made available under the
 * terms of the Eclipse Public License 2.0 which is available at
 * http://www.eclipse.org/legal/epl-2.0.
 *
 * SPDX-License-Identifier: EPL-2.0
 *
 * Contributors:
 *   Johannes Messmer - initial API and implementation and/or initial documentation
 *   Jose Cabral      - cleaning of namespaces
 *   Malte Grave, Alois Zoitl - reworked to allow multiple reading observers per
 *                      handle
 *******************************************************************************/

#pragma once

#include "forte/extevhan.h"
#include "forte/arch/forte_sync.h"
#include "forte/arch/forte_thread.h"
#include "forte/io/mapper/io_handle.h"

#include <atomic>
#include <string>

namespace forte::io {

  class IOConfigFBController;

  /*! @brief Abstract Device Controller
   *
   * Base class of the device controller implementation.
   * All hardware specific IO implementations should inherit from this class.
   *
   * Features:
   * - runs Device Controller in separate thread
   * - thread safe communication with the corresponding controller configuration fb (see #getState)
   * - base structure for safe startups and resets (see #init, #runLoop, and #deInit)
   * - automatic error handling and restart (see #IOConfigFBController)
   */
  class IODeviceController : public CExternalEventHandler, protected arch::CThread {
      friend class IOConfigFBController;

    public:
      /*! @brief Abstract configuration struct.
       *
       * The child controller should implement an own configuration struct, which inherits from this struct and is
       * initialized with default parameters. The controller configuration fb uses the #setConfig method to set the
       * runtime configuration.
       */
      struct Config {};

      /*! @brief Abstract descriptor of device handles.
       *
       * Used to exchange information about handles between the device controller and the corresponding
       * configuration fb. The device implementation should extend the struct with properties, which uniquely
       * identify the handle. The #initHandle method then creates an #IOHandle instance based on the handle
       * descriptor.
       */
      class HandleDescriptor {
        public:
          std::string const &mId;
          IOMapper::Direction mDirection;

          HandleDescriptor(std::string const &paId, IOMapper::Direction paDirection) :
              mId(paId),
              mDirection(paDirection) {
          }
      };

      /*! @brief State of the device controller, published to its configuration fb
       *
       * The controller thread sets the state and wakes up the configuration fb, which then reads the current state.
       * Wake-ups are not queued: when several changes happen before the fb looks, it sees the latest state.
       * Failed is final.
       */
      enum class EState {
        Initializing, //!< the thread has been started, #init has not finished yet
        Running, //!< #init succeeded, #runLoop is running
        Failed //!< #init failed or #runLoop returned with an error, see #mError
      };

      EState getState() const {
        return mState;
      }

      /*! @brief Sets the configuration of the controller
       *
       * @param paConfig Pointer to the configuration struct provided by the corresponding controller configuration
       * fb. Use *static_cast<CustomConfig*>(config) to retrieve the struct instance.
       */
      virtual void setConfig(Config *paConfig) = 0;

      /*! @brief Lets a process interface fb bound to an input handle emit its indication event
       *
       * Called when the value of an input handle has changed (see #checkForInputChanges and IOHandle::onChange) or
       * when an fb is bound to an input which is already set. Starts a new event chain for the fb, so the fb reads the
       * new value and emits its IND event in its own event chain execution thread. Safe to call from the controller
       * thread.
       *
       * @param paObserver Observer of the input handle, must be a CProcessInterfaceFB
       */
      void fireIndicationEvent(IOObserver &paObserver);

      /*! @brief Called after an output fb has written a new value into an output handle
       *
       * The new value is already stored in the handle (e.g., in the process image of an IOHandleBit). Override the
       * method to write it to the hardware or to trigger the next write cycle (see IODevicePollController).
       *
       * @attention Called in the event chain execution thread of the writing fb, not in the controller thread. Keep it
       * short and synchronize the access to data shared with #runLoop.
       *
       * @param paHandle Output handle which has been written
       */
      virtual void handleChangeEvent(IOHandle *paHandle);

    protected:
      explicit IODeviceController(CDeviceExecution &paDeviceExecution);

      /*! @brief Initializes the controller.
       *
       * The method should initialize and startup the controller.
       * All required hardware libraries should be started and checked for errors.
       * If the system requires an initialization sequence which is executed once at startup, place it here.
       * In case of an error, return an error description.
       *
       * All resources needed while the device runs are acquired here and released in #deInit. Hold them in RAII
       * members where possible. #deInit is called once after every call of this method, also if it failed.
       *
       * @return nullptr if the initialization was successful. Otherwise return an error description.
       */
      virtual const char *init() = 0;

      /*! @brief Contains the blocking run sequence.
       *
       * The method should implement the algorithm, which sets and gets the state of the hardware handles.
       * In case of a runtime error, set the #error property.
       * It should always check if the controller is still active (#isAlive method).
       * If the controller got inactive or an error occurred, the method should return.
       *
       * @attention Never use While(true) loops without any sleep methods. They would consume all processing power
       * and slow down FORTE.
       */
      virtual void runLoop() = 0;

      /*! @brief Deinitializes the controller.
       *
       * Stops all initialized hardware libraries.
       * Frees the allocated resources of the controller.
       * Called once after every call of #init on the controller thread, also if #init failed. It must therefore handle
       * partially acquired resources.
       */
      virtual void deInit() = 0;

      bool hasError() const;

      /*! @brief Error description of a failed #init or #runLoop
       *
       * Must point to a string which outlives the controller (e.g., a static string), as the configuration fb reads it
       * when the controller has failed.
       */
      const char *mError;

      using THandleList = std::vector<std::unique_ptr<IOHandle>>;

      /*! @brief Adds an IO handle to the controller
       *
       * This method is called by the corresponding configuration function block during the initialization.
       * The handle is automatically added to the correct list (#inputHandles and #outputHandles).
       * The handle lists should be accessed by the controller to read and write IOs.
       *
       * @param paHandleDescriptor Descriptor of the handle
       */
      virtual void addHandle(HandleDescriptor &paHandleDescriptor);

      /*! @brief Adds an IO handle to the controller
       *
       * This method is called by #addHandle or during the initialization, when a handler is already existing.
       * The handle is automatically added to the correct list (#inputHandles and #outputHandles).
       * The handle lists should be accessed by the controller to read and write IOs.
       *
       * @param paId Handler ID
       * @param paHandle Already exisiting handler, which gets added to the correct list.
       */
      virtual void addHandle(std::string const &paId, std::unique_ptr<IOHandle> paHandle);

      /*! @brief Initializer for all IO handles.
       *
       * The method is called when a configuration fb adds an handle via the #addHandle method.
       * It should return a handle instance based on the descriptor information.
       *
       * @param paHandleDescriptor Descriptor of the handle
       */
      virtual IOHandle *createIOHandle(HandleDescriptor &paHandleDescriptor) = 0;

      /*! @brief Iterates over all input handles and fires an indication event in case of a change.
       *
       * The method iterates over the #inputHandles list.
       * It checks if the input handle has a bound observer and then calls the #isHandleValueEqual method.
       * If the #isHandleValueEqual returns false, the indication event is fired for the bound observer.
       * @attention The method does only work if the #isHandleValueEqual is overridden.
       */
      void checkForInputChanges();

      /*! @brief Checks if the value of a handle has changed. Used by the #checkForInputChanges method.
       *
       * @param paHandle IOHandle which should be compared to the previous IO state
       * @return True if the current state is equal to the previous IO state. In case it has changed, return false.
       */
      virtual bool isHandleValueEqual(IOHandle &paHandle);

      /*! @brief Synchronizes the access to the #inputHandles and #outputHandles. Use it for iterations over the
       * lists. */
      arch::CSyncObject mHandleMutex;

      /*! @brief All input handles of the main controller
       * The list should only contain input handles of the main controller.
       * The list is managed by the #addHandle and #dropHandles method.
       * #dropHandles is called automatically during deinitialization.
       */
      THandleList mInputHandles;

      /*! @brief All output handles of the main controller
       * The list should only contain output handles of the main controller.
       * The list is managed by the #addHandle and #dropHandles method.
       * #dropHandles is called automatically during deinitialization.
       */
      THandleList mOutputHandles;

    private:
      std::atomic<IOConfigFBController *> mDelegate;

      std::atomic<EState> mState;

      //! Sets the state and wakes up the configuration fb
      void publishState(EState paState);

      /*! @brief Drops all handle instances which were previously added by the #addHandle method
       *
       * The method is automatically called during the deinitialization of the corresponding configuration function
       * block.
       */
      void dropHandles();

      void run() override;

      /*! @brief Ends the controller thread and waits for it
       *
       * Safe to call right after the thread has been started: the thread then returns before #init is called.
       */
      void endThread();

      /*! @brief Workaround: set before the thread is ended, so a thread which is not running yet skips #init
       *
       * Needed because CThreadBase sets a thread alive only when it starts running, which overrides an end requested
       * before. Can be replaced by isAlive() once CThreadBase sets the thread alive in start().
       */
      std::atomic<bool> mEndRequested;

      void addHandle(THandleList &paList, std::string const &paId, std::unique_ptr<IOHandle> paHandle);

      // Functions needed for the external event handler interface
      void enableHandler() override {
        // do nothing
      }
      void disableHandler() override {
        // do nothing
      }
  };

} // namespace forte::io
