#include "bookreplay/shadow_validation.hpp"

namespace bookreplay {

const char* modify_rule_name(ModifyRule rule) noexcept {
  switch (rule) {
    case ModifyRule::kBook:
      return "book";
    case ModifyRule::kNeverRequeue:
      return "never_requeue";
    case ModifyRule::kAlwaysRequeue:
      return "always_requeue";
  }
  return "<unknown>";
}

const char* shadow_cause_name(ShadowCause cause) noexcept {
  switch (cause) {
    case ShadowCause::kWithdrawnUnreached:
      return "withdrawn_unreached";
    case ShadowCause::kRefreshOrder:
      return "refresh_order";
    case ShadowCause::kPriorityBreach:
      return "priority_breach";
    case ShadowCause::kUnplacedFill:
      return "unplaced_fill";
    case ShadowCause::kUnattributed:
      return "unattributed";
    case ShadowCause::kUnexplained:
      return "unexplained";
  }
  return "<unknown>";
}

}  // namespace bookreplay
