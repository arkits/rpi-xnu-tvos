/*
 * What a UIPress means, whichever device it comes from. With nothing between them and the view, a keyboard's keys (the
 * Pi's USB keyboards and air-mouse remotes, the serial console's keys) arrive with a type of their own, 2000 and the
 * HID usage, not as the remote's arrows and Select; only Escape comes as Menu.
 */
#import <UIKit/UIKit.h>

static inline UIPressType
press_type(UIPress *p)
{
	switch (p.key ? p.key.keyCode : 0) {
	case UIKeyboardHIDUsageKeyboardUpArrow: return UIPressTypeUpArrow;
	case UIKeyboardHIDUsageKeyboardDownArrow: return UIPressTypeDownArrow;
	case UIKeyboardHIDUsageKeyboardLeftArrow: return UIPressTypeLeftArrow;
	case UIKeyboardHIDUsageKeyboardRightArrow: return UIPressTypeRightArrow;
	case UIKeyboardHIDUsageKeyboardReturnOrEnter:
	case UIKeyboardHIDUsageKeypadEnter: return UIPressTypeSelect;
	case UIKeyboardHIDUsageKeyboardEscape: return UIPressTypeMenu;
	case UIKeyboardHIDUsageKeyboardPageUp: return UIPressTypePageUp;
	case UIKeyboardHIDUsageKeyboardPageDown: return UIPressTypePageDown;
	default: return p.type;
	}
}
