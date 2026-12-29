#pragma once

// Source names used by existing product consumers.
#define ABC_COMPATIBILITY_FIELD nte_compatibility
#define ABC_MENU_ITEM_ALIAS NteEscMenuButton
#define ABC_MENU_COUNT_FIELD nte_esc_menu_buttons
// Existing callers take &ResourceLedger::Release without an explicit cast.
#define ABC_LEDGER_SINGLE_RELEASE 1
