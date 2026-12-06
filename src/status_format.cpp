#include "status_format.h"

namespace tapir::status {

std::wstring_view pasteFailure(paste::Failure failure) noexcept {
    switch (failure) {
    case paste::Failure::InvalidTarget:
        return L"Could not paste: the previous window went away";
    case paste::Failure::RestoreFailed:
        return L"Could not paste: Windows did not give focus back to that window";
    case paste::Failure::TimeoutBeforeWrite:
    case paste::Failure::TimeoutBeforeKeys:
        return L"Could not paste: that window did not take focus";
    case paste::Failure::WriteFailed:
        return L"Could not paste: another app is holding the clipboard";
    case paste::Failure::KeysFailed:
        return L"Could not paste: the keypress could not be sent";
    case paste::Failure::None:
        break;
    }
    return {};
}

std::wstring_view launchFailure() noexcept {
    return L"Could not open the app: Windows refused the launch";
}

}  // namespace tapir::status
