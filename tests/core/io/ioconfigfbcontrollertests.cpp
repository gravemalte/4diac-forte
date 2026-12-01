/*******************************************************************************
 * Copyright (c) 2026 Malte Grave
 *
 * This program and the accompanying materials are made available under the
 * terms of the Eclipse Public License 2.0 which is available at
 * http://www.eclipse.org/legal/epl-2.0.
 *
 * SPDX-License-Identifier: EPL-2.0
 *
 * Contributors:
 *   Malte Grave - initial API and implementation
 *******************************************************************************/

#include <boost/test/unit_test.hpp>

#include <atomic>
#include <string>

#include "forte/funcbloc.h"
#include "forte/datatypes/forte_bool.h"
#include "forte/datatypes/forte_wstring.h"
#include "forte/io/configFB/io_configFB_controller.h"
#include "forte/io/device/io_controller.h"

#include "../fbtests/fbtesterglobalfixture.h"
#include "../../../core/src/typelib_internal.h"

using namespace forte::literals;

/* Tests for the shutdown of IOConfigFBController.
 *
 * Stopping the device controller writes STATUS(), which goes through a pure virtual method getDO().
 * We have a new design requirement that all cleanup happens in deinitialize(), while the object is still complete, and
 * the destructor is defaulted. These tests check that deinitialize() fully stops the controller, so that the following
 * delete has nothing left to do and runs cleanly.
 */
namespace forte::io::test {

  namespace {
    struct SControllerProbe {
        std::atomic<bool> mRunLoopEntered{false};
        std::atomic<int> mDeInitCalls{0};
        std::atomic<int> mDestroyed{0};
        std::atomic<int> mCreated{0};
        std::atomic<int> mInitCalls{0};
        //! number of upcoming controller init() calls that report an error
        std::atomic<int> mFailingInits{0};

        void reset() {
          mFailingInits = 0;
          mCreated = 0;
          mInitCalls = 0;
          mRunLoopEntered = false;
          mDeInitCalls = 0;
          mDestroyed = 0;
        }
    };

    SControllerProbe gProbe;

    class CMockDeviceController : public IODeviceController {
      public:
        explicit CMockDeviceController(CDeviceExecution &paDeviceExecution) : IODeviceController(paDeviceExecution) {
          ++gProbe.mCreated;
        }

        ~CMockDeviceController() override {
          ++gProbe.mDestroyed;
        }

        void setConfig(Config *) override {
        }

      protected:
        const char *init() override {
          ++gProbe.mInitCalls;
          if (gProbe.mFailingInits > 0) {
            --gProbe.mFailingInits;
            return "init failed";
          }
          return nullptr;
        }

        void runLoop() override {
          gProbe.mRunLoopEntered = true;
          while (isAlive()) {
            sleepThread(1);
          }
        }

        void deInit() override {
          ++gProbe.mDeInitCalls;
        }

        IOHandle *createIOHandle(HandleDescriptor &) override {
          return nullptr;
        }
    };

    const auto cEventInputNames = std::array{"INIT"_STRID};
    const auto cEventInputTypeIds = std::array{"EInit"_STRID};
    const auto cEventOutputNames = std::array{"INITO"_STRID, "IND"_STRID};
    const auto cEventOutputTypeIds = std::array{"EInit"_STRID, "Event"_STRID};
    const auto cDataInputNames = std::array{"QI"_STRID};
    const auto cDataOutputNames = std::array{"QO"_STRID, "STATUS"_STRID};
    const SFBInterfaceSpec cFBInterfaceSpec = {
        .mEINames = cEventInputNames,
        .mEITypeNames = cEventInputTypeIds,
        .mEONames = cEventOutputNames,
        .mEOTypeNames = cEventOutputTypeIds,
        .mDINames = cDataInputNames,
        .mDONames = cDataOutputNames,
        .mDIONames = {},
        .mSocketNames = {},
        .mPlugNames = {},
    };

    class CMockIOConfigFB : public IOConfigFBController {
      public:
        explicit CMockIOConfigFB(CFBContainer &paContainer) :
            IOConfigFBController(paContainer, cFBInterfaceSpec, "MockIOConfig"_STRID),
            var_QI(false_BOOL),
            var_QO(false_BOOL),
            var_STATUS(u""_WSTRING),
            conn_INITO(*this, 0),
            conn_IND(*this, 1),
            conn_QI(nullptr),
            conn_QO(*this, 0, var_QO),
            conn_STATUS(*this, 1, var_STATUS) {
        }

        StringId getFBTypeId() const override {
          return "MockIOConfig"_STRID;
        }

        /*! Start the device controller without an event chain executor.
         *
         * The startup notification of the controller is then dropped by the device execution, so the test thread
         * is the only one touching the FB and the test stays deterministic.
         */
        bool startController() {
          return init(nullptr);
        }

        //! Simulate an error notification from the device controller (as GPIOChip does on a failed line request)
        void notifyError(const char *paMsg) {
          handleNotification(IODeviceController::NotificationType::Error, paMsg, nullptr);
        }

        //! When true, onStop is deferred like IOConfigFBMultiMaster does when slaves are attached
        bool mDeferStop = false;
        bool mStopPending = false;

        /*! Deliver the notification the device controller has prepared, as the device execution would.
         *
         * Without an event chain executor the device execution drops the event, so the test delivers it on its own.
         */
        void deliverPendingNotification() {
          executeEvent(cgExternalEventID, nullptr);
        }

        //! Simulate an INIT event with QI = FALSE
        void sendInitMinus() {
          var_QI = false_BOOL;
          executeEvent(scmEventINITID, nullptr);
        }

        void completeDeferredStop() {
          mStopPending = false;
          IOConfigFBController::onStop(nullptr);
        }

        void onStop(CEventChainExecutionThread *const paECET) override {
          if (mDeferStop) {
            mStopPending = true;
            return;
          }
          IOConfigFBController::onStop(paECET);
        }

        CIEC_BOOL var_QI;
        CIEC_BOOL var_QO;
        CIEC_WSTRING var_STATUS;

        CEventConnection conn_INITO;
        CEventConnection conn_IND;
        CDataConnection *conn_QI;
        COutDataConnection<CIEC_BOOL> conn_QO;
        COutDataConnection<CIEC_WSTRING> conn_STATUS;

        CIEC_ANY *getDI(size_t paIndex) override {
          return (0 == paIndex) ? &var_QI : nullptr;
        }

        CIEC_ANY *getDO(size_t paIndex) override {
          switch (paIndex) {
            case 0: return &var_QO;
            case 1: return &var_STATUS;
          }
          return nullptr;
        }

        CEventConnection *getEOConUnchecked(TPortId paIndex) override {
          switch (paIndex) {
            case 0: return &conn_INITO;
            case 1: return &conn_IND;
          }
          return nullptr;
        }

        CDataConnection **getDIConUnchecked(TPortId paIndex) override {
          return (0 == paIndex) ? &conn_QI : nullptr;
        }

        CDataConnection *getDOConUnchecked(TPortId paIndex) override {
          switch (paIndex) {
            case 0: return &conn_QO;
            case 1: return &conn_STATUS;
          }
          return nullptr;
        }

      protected:
        IODeviceController *createDeviceController(CDeviceExecution &paDeviceExecution) override {
          return new CMockDeviceController(paDeviceExecution);
        }

        void setConfig() override {
        }

      private:
        void readInputData(TEventID) override {
        }

        void writeOutputData(TEventID) override {
        }

        void setInitialValues() override {
        }
    };

    bool waitForRunLoop() {
      for (int i = 0; i < 2000 && !gProbe.mRunLoopEntered; ++i) {
        arch::CThread::sleepThread(1);
      }
      return gProbe.mRunLoopEntered;
    }

    /*! Creates an initialized mock FB with a running device controller */
    CMockIOConfigFB *createRunningFB() {
      auto *fb = new CMockIOConfigFB(forte::test::CFBTestDataGlobalFixture::getResource());
      BOOST_REQUIRE(fb->initialize());
      BOOST_REQUIRE(fb->startController());
      BOOST_REQUIRE(nullptr != fb->getDeviceController());
      BOOST_REQUIRE(waitForRunLoop());
      return fb;
    }

    //! the controller thread calls deInit() after it has prepared its error notification
    bool waitForDeInitCalls(int paCount) {
      for (int i = 0; i < 10000 && gProbe.mDeInitCalls < paCount; ++i) {
        arch::CThread::sleepThread(1);
      }
      return gProbe.mDeInitCalls >= paCount;
    }

    //! restarted controllers are started with a delay of mErrorCounter seconds
    bool waitForInitCalls(int paCount) {
      for (int i = 0; i < 10000 && gProbe.mInitCalls < paCount; ++i) {
        arch::CThread::sleepThread(1);
      }
      return gProbe.mInitCalls >= paCount;
    }

    struct SProbeFixture {
        SProbeFixture() {
          gProbe.reset();
        }
    };
  } // namespace

  BOOST_FIXTURE_TEST_SUITE(IOConfigFBController_Shutdown, SProbeFixture)

  BOOST_AUTO_TEST_CASE(deinitializeStopsRunningController) {
    CMockIOConfigFB *fb = createRunningFB();

    fb->deinitialize();

    BOOST_TEST(fb->getDeviceController() == nullptr);
    BOOST_TEST(gProbe.mDeInitCalls == 1);
    BOOST_TEST(gProbe.mDestroyed == 1);
    BOOST_TEST(std::string(fb->var_STATUS.getValue()) == "Stopped");

    delete fb;

    // the defaulted destructor must not touch the (in our case, the already released) controller
    BOOST_TEST(gProbe.mDeInitCalls == 1);
    BOOST_TEST(gProbe.mDestroyed == 1);
  }

  BOOST_AUTO_TEST_CASE(deleteFBStopsRunningController) {
    CMockIOConfigFB *fb = createRunningFB();

    BOOST_TEST(forte::deleteFB(fb));

    BOOST_TEST(gProbe.mDeInitCalls == 1);
    BOOST_TEST(gProbe.mDestroyed == 1);
  }

  BOOST_AUTO_TEST_CASE(deinitializeWithoutControllerIsNoop) {
    auto *fb = new CMockIOConfigFB(forte::test::CFBTestDataGlobalFixture::getResource());
    BOOST_REQUIRE(fb->initialize());

    fb->deinitialize();
    fb->deinitialize();

    BOOST_TEST(fb->getDeviceController() == nullptr);
    BOOST_TEST(std::string(fb->var_STATUS.getValue()).empty());
    BOOST_TEST(gProbe.mDestroyed == 0);

    delete fb;
  }

  BOOST_AUTO_TEST_SUITE_END()

  BOOST_FIXTURE_TEST_SUITE(IOConfigFBController_ErrorRestart, SProbeFixture)

  //! Synchronous onStop (GPIOChip and every plain IOConfigFBController): an error must recreate the controller
  BOOST_AUTO_TEST_CASE(errorRestartsControllerSyncStop) {
    CMockIOConfigFB *fb = createRunningFB();
    IODeviceController *first = fb->getDeviceController();

    fb->notifyError("boom");

    BOOST_TEST(gProbe.mDestroyed == 1);
    BOOST_TEST(gProbe.mCreated == 2);
    BOOST_TEST(fb->getDeviceController() != nullptr);
    BOOST_TEST(fb->getDeviceController() != first);
    BOOST_TEST(std::string(fb->var_STATUS.getValue()) == "boom");
    BOOST_TEST(waitForInitCalls(2));

    fb->deinitialize();
    BOOST_TEST(fb->getDeviceController() == nullptr);
    BOOST_TEST(gProbe.mDestroyed == 2);
    delete fb;
  }

  //! After smMaxErrors (5) consecutive errors the FB must give up and not restart again
  BOOST_AUTO_TEST_CASE(errorRestartStopsAfterMaxErrors) {
    CMockIOConfigFB *fb = createRunningFB();

    for (int i = 1; i <= 4; ++i) {
      fb->notifyError("boom");
      BOOST_TEST(fb->getDeviceController() != nullptr);
      BOOST_TEST(gProbe.mCreated == i + 1);
      BOOST_TEST(waitForInitCalls(i + 1));
    }
    fb->notifyError("final");
    BOOST_TEST(fb->getDeviceController() == nullptr);
    BOOST_TEST(gProbe.mCreated == 5);
    BOOST_TEST(gProbe.mDestroyed == 5);
    BOOST_TEST(fb->var_QO == false);

    delete fb;
  }

  //! Deferred onStop (IOConfigFBMultiMaster with attached slaves): restart must happen once stopped() is reached
  BOOST_AUTO_TEST_CASE(errorRestartsControllerDeferredStop) {
    CMockIOConfigFB *fb = createRunningFB();
    fb->mDeferStop = true;

    fb->notifyError("boom");
    BOOST_TEST(fb->mStopPending);
    BOOST_TEST(gProbe.mDestroyed == 0);

    // slaves confirm the stop -> stopped() is called
    fb->completeDeferredStop();

    BOOST_TEST(gProbe.mDestroyed == 1);
    BOOST_TEST(gProbe.mCreated == 2);
    BOOST_TEST(fb->getDeviceController() != nullptr);
    BOOST_TEST(waitForInitCalls(2));

    fb->mDeferStop = false;
    fb->deinitialize();
    delete fb;
  }

  //! An error delivered through executeEvent replaces mController; executeEvent must not touch the deleted one
  BOOST_AUTO_TEST_CASE(errorNotificationRestartsController) {
    gProbe.mFailingInits = 1;
    auto *fb = new CMockIOConfigFB(forte::test::CFBTestDataGlobalFixture::getResource());
    BOOST_REQUIRE(fb->initialize());
    BOOST_REQUIRE(fb->startController());
    BOOST_REQUIRE(waitForDeInitCalls(1));

    fb->deliverPendingNotification();

    BOOST_TEST(gProbe.mDestroyed == 1);
    BOOST_TEST(gProbe.mCreated == 2);
    BOOST_TEST(fb->getDeviceController() != nullptr);
    BOOST_TEST(std::string(fb->var_STATUS.getValue()) == "init failed");
    BOOST_TEST(waitForRunLoop());

    fb->deinitialize();
    delete fb;
  }

  //! After the last allowed error mController is gone; executeEvent must not dereference it
  BOOST_AUTO_TEST_CASE(errorNotificationGivesUpAfterMaxErrors) {
    gProbe.mFailingInits = 5;
    auto *fb = new CMockIOConfigFB(forte::test::CFBTestDataGlobalFixture::getResource());
    BOOST_REQUIRE(fb->initialize());
    BOOST_REQUIRE(fb->startController());

    for (int i = 1; i <= 5; ++i) {
      BOOST_REQUIRE(waitForDeInitCalls(i));
      fb->deliverPendingNotification();
    }

    BOOST_TEST(fb->getDeviceController() == nullptr);
    BOOST_TEST(gProbe.mCreated == 5);
    BOOST_TEST(gProbe.mDestroyed == 5);
    BOOST_TEST(fb->var_QO == false);

    delete fb;
  }

  //! An INIT- while the deferred stop of a recovery attempt is pending must cancel the restart
  BOOST_AUTO_TEST_CASE(initMinusCancelsPendingRestart) {
    CMockIOConfigFB *fb = createRunningFB();
    fb->mDeferStop = true;

    fb->notifyError("boom");
    BOOST_TEST(fb->mStopPending);

    fb->sendInitMinus();
    fb->completeDeferredStop();

    BOOST_TEST(gProbe.mDestroyed == 1);
    BOOST_TEST(gProbe.mCreated == 1);
    BOOST_TEST(fb->getDeviceController() == nullptr);
    BOOST_TEST(std::string(fb->var_STATUS.getValue()) == "Stopped");

    delete fb;
  }

  BOOST_AUTO_TEST_SUITE_END()

} // namespace forte::io::test
