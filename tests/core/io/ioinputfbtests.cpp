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
#include <memory>
#include <string>

#include "forte/resource.h"
#include "forte/datatypes/forte_bool.h"
#include "forte/io/IX_fbt.h"
#include "forte/io/device/io_controller.h"
#include "forte/io/mapper/io_handle.h"
#include "forte/io/mapper/io_mapper.h"

#include "../fbtests/fbtesterglobalfixture.h"

using namespace forte::literals;

/* Tests for input FBs while they are stopped.
 *
 * A stopped input FB keeps its last value and sends no IND. When it is started again, it takes the current value and
 * sends an IND only if the value has changed while it was stopped.
 */
namespace forte::io::test {

  namespace {
    //! Controller which is never started, it only owns the handle and forwards the indication events
    class CIdleDeviceController : public IODeviceController {
      public:
        CIdleDeviceController() :
            IODeviceController(forte::test::CFBTestDataGlobalFixture::getDevice().getDeviceExecution()) {
        }

        void setConfig(Config *) override {
        }

      protected:
        const char *init() override {
          return nullptr;
        }

        void runLoop() override {
        }

        void deInit() override {
        }

        IOHandle *createIOHandle(HandleDescriptor &) override {
          return nullptr;
        }
    };

    class CTestBoolInputHandle : public IOHandle {
      public:
        explicit CTestBoolInputHandle(IODeviceController &paController) :
            IOHandle(paController, IOMapper::In, CIEC_ANY::e_BOOL) {
        }

        void set(const CIEC_ANY &) override {
        }

        void get(CIEC_ANY &paValue) override {
          static_cast<CIEC_BOOL &>(paValue) = CIEC_BOOL(mValue);
        }

        std::atomic<bool> mValue{false};
    };

    constexpr TEventID cINDEventOutput = 2;
    constexpr TEventID cINITEventInput = 0;

    struct SInputFixture {
        SInputFixture() :
            mHandle(mController),
            mFB(std::make_unique<FORTE_IX>("TestIX"_STRID, forte::test::CFBTestDataGlobalFixture::getResource())) {
          BOOST_REQUIRE(IOMapper::getInstance().registerHandle(cId, mHandle));
          BOOST_REQUIRE(mFB->initialize());
          BOOST_REQUIRE(EMGMResponse::Ready == mFB->changeExecutionState(EMGMCommandType::Start));
          mFB->var_QI = true_BOOL;
          mFB->var_PARAMS = CIEC_STRING(std::string(cId));
          // INIT with the event chain execution thread of the resource, which then delivers the IND events
          mFB->receiveInputEvent(cINITEventInput,
                                 forte::test::CFBTestDataGlobalFixture::getResource().getResourceEventExecution());
          BOOST_REQUIRE(mFB->var_QO == true);
        }

        ~SInputFixture() {
          mFB->changeExecutionState(EMGMCommandType::Kill);
          mFB.reset();
          IOMapper::getInstance().deregisterHandle(mHandle);
        }

        TForteUInt32 indCount() {
          return mFB->getEOMonitorData(cINDEventOutput);
        }

        //! Waits until the IND count has reached the given number
        bool waitForIndCount(TForteUInt32 paCount) {
          for (int i = 0; i < 2000 && indCount() < paCount; ++i) {
            arch::CThread::sleepThread(1);
          }
          return indCount() >= paCount;
        }

        //! Lets the IND events which are already queued pass through the resource
        static void settle() {
          arch::CThread::sleepThread(50);
        }

        static constexpr const char *cId = "ioinputfbtests.input";

        CIdleDeviceController mController;
        CTestBoolInputHandle mHandle;
        std::unique_ptr<FORTE_IX> mFB;
    };
  } // namespace

  BOOST_FIXTURE_TEST_SUITE(IOInputFB_ExecutionState, SInputFixture)

  //! A running input FB takes a changed value and sends an IND
  BOOST_AUTO_TEST_CASE(runningFBTakesChange) {
    settle();
    const TForteUInt32 before = indCount();

    mHandle.mValue = true;
    mHandle.onChange();

    BOOST_TEST(mFB->var_IN == true);
    BOOST_TEST(waitForIndCount(before + 1));
  }

  //! A stopped input FB keeps its value and sends no IND, after the Start it takes the change and sends one IND
  BOOST_AUTO_TEST_CASE(stoppedFBTakesChangeOnStart) {
    settle();
    const TForteUInt32 before = indCount();
    BOOST_REQUIRE(EMGMResponse::Ready == mFB->changeExecutionState(EMGMCommandType::Stop));

    mHandle.mValue = true;
    mHandle.onChange();
    settle();
    BOOST_TEST(mFB->var_IN == false);
    BOOST_TEST(indCount() == before);

    BOOST_REQUIRE(EMGMResponse::Ready == mFB->changeExecutionState(EMGMCommandType::Start));
    BOOST_TEST(mFB->var_IN == true);
    BOOST_TEST(waitForIndCount(before + 1));
    settle();
    BOOST_TEST(indCount() == before + 1);
  }

  //! A value which has not changed while the FB was stopped sends no IND on Start
  BOOST_AUTO_TEST_CASE(unchangedValueSendsNoIndOnStart) {
    settle();
    const TForteUInt32 before = indCount();
    BOOST_REQUIRE(EMGMResponse::Ready == mFB->changeExecutionState(EMGMCommandType::Stop));
    BOOST_REQUIRE(EMGMResponse::Ready == mFB->changeExecutionState(EMGMCommandType::Start));

    settle();
    BOOST_TEST(mFB->var_IN == false);
    BOOST_TEST(indCount() == before);
  }

  //! A value which changed and changed back while the FB was stopped sends no IND on Start
  BOOST_AUTO_TEST_CASE(valueChangedBackSendsNoIndOnStart) {
    settle();
    const TForteUInt32 before = indCount();
    BOOST_REQUIRE(EMGMResponse::Ready == mFB->changeExecutionState(EMGMCommandType::Stop));

    mHandle.mValue = true;
    mHandle.onChange();
    mHandle.mValue = false;
    mHandle.onChange();

    BOOST_REQUIRE(EMGMResponse::Ready == mFB->changeExecutionState(EMGMCommandType::Start));
    settle();
    BOOST_TEST(mFB->var_IN == false);
    BOOST_TEST(indCount() == before);
  }

  BOOST_AUTO_TEST_SUITE_END()

} // namespace forte::io::test
