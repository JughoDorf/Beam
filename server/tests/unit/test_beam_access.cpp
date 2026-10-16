/**
 * @file tests/unit/test_beam_access.cpp
 * @brief Regression tests for Beam client restrictions and account grants.
 */
#include <gtest/gtest.h>
#include "src/beam/access.h"

using crypto::PERM;

TEST(BeamAccess, ViewOnlyBlocksDesktopButPreservesGrantedGamepad) {
  const auto rights = beam::access::effective_permissions(PERM::_all, true);
  EXPECT_TRUE(!(rights & beam::access::desktop_inputs));
  EXPECT_EQ(rights & PERM::input_controller, PERM::input_controller);
}

TEST(BeamAccess, ViewOnlyBlocksClipboardInBothDirections) {
  const auto rights = beam::access::effective_permissions(PERM::_all, true);
  EXPECT_TRUE(!(rights & PERM::clipboard_read));
  EXPECT_TRUE(!(rights & PERM::clipboard_set));
}

TEST(BeamAccess, ViewOnlyStillListsAndWatchesScreens) {
  const auto rights = beam::access::effective_permissions(PERM::_all, true);
  EXPECT_EQ(rights & PERM::_all_actions, PERM::_all_actions);
}

TEST(BeamAccess, AccountUpdateCannotRestoreInputInViewOnlySession) {
  const auto before = beam::access::effective_permissions(PERM::_default, true);
  const auto after = beam::access::effective_permissions(PERM::_all, true);
  EXPECT_TRUE(!(before & PERM::_all_inputs));
  EXPECT_TRUE(!(after & beam::access::desktop_inputs));
  EXPECT_TRUE(!(after & PERM::clipboard_set));
}

TEST(BeamAccess, EveryCombinationKeepsDesktopAndControllerIndependent) {
  for (bool enabled : {false, true}) for (bool desktop : {false, true}) for (bool gamepad : {false, true}) {
    const auto account = beam::access::account_permissions(enabled, desktop, gamepad);
    for (bool view : {false, true}) for (bool preview : {false, true}) {
      const auto rights = beam::access::effective_permissions(account, view, preview);
      EXPECT_EQ(!!(rights & PERM::input_controller), enabled && gamepad && !preview);
      EXPECT_EQ(!!(rights & beam::access::desktop_inputs), enabled && desktop && !view);
      EXPECT_EQ(!!(rights & PERM::clipboard_set), enabled && desktop && !view);
      EXPECT_EQ(!!(rights & PERM::clipboard_read), enabled && desktop && !view);
      EXPECT_TRUE(!(rights & ~account));
    }
  }
}

TEST(BeamAccess, GamepadOnlyAccountCannotGainKeyboardOrMouseByDisablingViewOnly) {
  const auto account = beam::access::account_permissions(true, false, true);
  const auto rights = beam::access::effective_permissions(account, false);
  EXPECT_TRUE(!(rights & (PERM::input_kbd | PERM::input_mouse | PERM::input_pen | PERM::input_touch)));
  EXPECT_EQ(rights & PERM::input_controller, PERM::input_controller);
}

TEST(BeamAccess, PreviewRestrictionSurvivesAccountPermissionUpdates) {
  const auto rights = beam::access::effective_permissions(PERM::_all, true, true);
  EXPECT_TRUE(!(rights & PERM::_all_inputs));
  EXPECT_TRUE(!(rights & (PERM::clipboard_read | PERM::clipboard_set)));
}

TEST(BeamAccess, TurningOffViewOnlyDoesNotElevateAViewerAccount) {
  EXPECT_EQ(beam::access::effective_permissions(PERM::_default, false), PERM::_default);
}

TEST(BeamAccess, DisabledAccountHasNoRightsInEitherMode) {
  EXPECT_EQ(beam::access::effective_permissions(PERM::_no, true), PERM::_no);
  EXPECT_EQ(beam::access::effective_permissions(PERM::_no, false), PERM::_no);
}

TEST(BeamAccess, FullControlPreservesLimitedAccountGrants) {
  const auto limited = PERM::view | PERM::list | PERM::input_mouse;
  EXPECT_EQ(beam::access::effective_permissions(limited, false), limited);
  EXPECT_TRUE(!(beam::access::effective_permissions(limited, true) & PERM::_all_inputs));
}
