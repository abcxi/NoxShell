#include "MacTitleBarControls.h"

#include <QMainWindow>
#include <QTabBar>
#include <QPointer>
#include <QMenu>
#include <QAction>
#include <QBuffer>

#import <AppKit/AppKit.h>
#import <objc/runtime.h>

#include <utility>

namespace {

char kTitleBarControlsKey;

NSImage *symbolImage(NSString *name, NSString *fallbackName)
{
    NSImage *image = nil;
    if (@available(macOS 11.0, *)) {
        image = [NSImage imageWithSystemSymbolName:name accessibilityDescription:nil];
    }
    if (!image) image = [NSImage imageNamed:fallbackName];
    [image setTemplate:YES];
    return image;
}

NSWindow *nativeWindow(QMainWindow *window)
{
    if (!window) return nil;
    auto *nativeViewPointer = reinterpret_cast<void *>(window->winId());
    NSView *nativeView = (__bridge NSView *)nativeViewPointer;
    return nativeView.window;
}

} // namespace

@interface NoxShellSessionTabButton : NSButton
@property(nonatomic) NSInteger selectionMode;
@end

@implementation NoxShellSessionTabButton
- (void)mouseDown:(NSEvent *)event
{
    const auto flags = event.modifierFlags;
    self.selectionMode = (flags & NSEventModifierFlagShift) ? 2
        : (flags & (NSEventModifierFlagCommand | NSEventModifierFlagControl)) ? 1 : 0;
    [super mouseDown:event];
}
@end

@interface NoxShellTitleBarControlsBridge : NSObject <NSMenuDelegate> {
@public
    std::function<void()> addConnectionHandler;
    std::function<void()> serverManagerHandler;
    std::function<void()> localTerminalHandler;
    std::function<void()> monitorHandler;
    std::function<void()> settingsHandler;
    std::function<void(int)> themeHandler;
    QPointer<QTabBar> sessionTabs;
}
@property(nonatomic, strong) NSButton *addButton;
@property(nonatomic, strong) NSPopover *addPopover;
@property(nonatomic, strong) NSButton *monitorButton;
@property(nonatomic, strong) NSButton *managementButton;
@property(nonatomic, strong) NSScrollView *tabsScroll;
@property(nonatomic, strong) NSView *tabsDocument;
@property(nonatomic, weak) NSWindow *window;
@property(nonatomic, strong) id resizeObserver;
@property(nonatomic, strong) NSButton *settingsButton;
@property(nonatomic, strong) NSButton *themeButton;
@property(nonatomic, strong) NSMenu *themeMenu;
@property(nonatomic, strong) NSTitlebarAccessoryViewController *leftController;
@property(nonatomic, strong) NSTitlebarAccessoryViewController *rightController;
- (void)toggleMonitor:(id)sender;
- (void)addConnection:(id)sender;
- (void)openSavedConnection:(id)sender;
- (void)openServerManager:(id)sender;
- (void)openLocalTerminal:(id)sender;
- (void)openSettings:(id)sender;
- (void)showThemeMenu:(id)sender;
- (void)selectTheme:(id)sender;
- (void)activateSessionTab:(id)sender;
- (void)closeSessionTab:(id)sender;
- (void)sessionTabMenuAction:(id)sender;
- (void)rebuildSessionTabs;
- (void)resizeSessionTabs;
@end

@implementation NoxShellTitleBarControlsBridge
- (void)dealloc
{
    if (self.resizeObserver) [NSNotificationCenter.defaultCenter removeObserver:self.resizeObserver];
}

- (void)activateSessionTab:(id)sender
{
    if (!sessionTabs) return;
    const int index = static_cast<int>([(NSButton *)sender tag]);
    const int mode = static_cast<int>(((NoxShellSessionTabButton *)sender).selectionMode);
    auto *menu = sessionTabs->window()->findChild<QMenu *>(QStringLiteral("terminalTabMenu"));
    if (menu) QMetaObject::invokeMethod(menu->parent(), "selectSessionTab", Qt::DirectConnection, Q_ARG(int, index), Q_ARG(int, mode));
}

- (void)menuNeedsUpdate:(NSMenu *)menu
{
    if (!sessionTabs || menu.numberOfItems == 0) return;
    auto *source = sessionTabs->window()->findChild<QMenu *>(QStringLiteral("terminalTabMenu"));
    if (!source) return;
    const int index = static_cast<int>([menu itemAtIndex:0].tag / 100);
    bool prepared = false;
    QMetaObject::invokeMethod(source->parent(), "prepareTabContextMenu", Qt::DirectConnection,
        Q_RETURN_ARG(bool, prepared), Q_ARG(int, index));
    for (NSMenuItem *item in menu.itemArray) {
        if (item.isSeparatorItem) continue;
        const int action = static_cast<int>(item.tag % 100);
        item.enabled = prepared && action < source->actions().size() && source->actions()[action]->isEnabled();
    }
}

- (void)closeSessionTab:(id)sender
{
    if (!sessionTabs) return;
    emit sessionTabs->tabCloseRequested(static_cast<int>([(NSButton *)sender tag]));
}

- (void)sessionTabMenuAction:(id)sender
{
    if (!sessionTabs) return;
    const auto tag = [(NSMenuItem *)sender tag];
    auto *menu = sessionTabs->window()->findChild<QMenu *>(QStringLiteral("terminalTabMenu"));
    if (!menu) return;
    const int index = static_cast<int>(tag / 100);
    bool prepared = false;
    QMetaObject::invokeMethod(menu->parent(), "prepareTabContextMenu", Qt::DirectConnection,
        Q_RETURN_ARG(bool, prepared), Q_ARG(int, index));
    const int action = static_cast<int>(tag % 100);
    if (prepared && action < menu->actions().size()) menu->actions().at(action)->trigger();
}

- (void)resizeSessionTabs
{
    if (!self.tabsScroll || !sessionTabs) return;
    const CGFloat width = std::max<CGFloat>(30, std::min<CGFloat>(self.window.frame.size.width - 264,
        sessionTabs->count() * 148 + 30));
    self.tabsScroll.frame = NSMakeRect(32, 0, width, 28);
    self.leftController.view.frame = NSMakeRect(0, 0, 32 + width, 28);
    self.window.titleVisibility = NSWindowTitleHidden;
}

- (void)rebuildSessionTabs
{
    if (!sessionTabs || !self.tabsDocument) return;
    for (NSView *view in [self.tabsDocument.subviews copy]) [view removeFromSuperview];
    const int count = sessionTabs->count();
    self.tabsScroll.hidden = NO;
    const bool managementActive = sessionTabs->property("managementActive").toBool();
    self.managementButton.wantsLayer = YES;
    self.managementButton.layer.cornerRadius = 4;
    self.managementButton.layer.backgroundColor = (managementActive
        ? [NSColor.controlAccentColor colorWithAlphaComponent:0.16] : NSColor.clearColor).CGColor;
    self.managementButton.contentTintColor = managementActive ? NSColor.controlAccentColor : NSColor.secondaryLabelColor;
    for (int index = 0; index < count; ++index) {
        const bool selected = !managementActive && index == sessionTabs->currentIndex();
        const auto mergedSelection = sessionTabs->property("multiSelectedTabs").toList();
        const bool multiSelected = !managementActive && mergedSelection.size() > 1 && mergedSelection.contains(index);
        auto *tab = [[NSView alloc] initWithFrame:NSMakeRect(index * 148, 0, 146, 28)];
        tab.wantsLayer = YES;
        tab.layer.cornerRadius = 4;
        tab.layer.backgroundColor = (selected ? [NSColor.controlAccentColor colorWithAlphaComponent:0.16]
            : NSColor.clearColor).CGColor;
        tab.layer.borderWidth = multiSelected ? 1.5 : 0;
        tab.layer.borderColor = NSColor.controlAccentColor.CGColor;
        auto *button = [[NoxShellSessionTabButton alloc] initWithFrame:NSMakeRect(4, 2, 115, 24)];
        button.title = sessionTabs->tabText(index).toNSString();
        button.target = self; button.action = @selector(activateSessionTab:);
        button.bordered = NO;
        button.tag = index;
        button.font = [NSFont systemFontOfSize:12 weight:selected ? NSFontWeightSemibold : NSFontWeightRegular];
        button.alignment = NSTextAlignmentLeft;
        button.lineBreakMode = NSLineBreakByTruncatingTail;
        button.toolTip = sessionTabs->tabToolTip(index).toNSString();
        button.accessibilityIdentifier = [NSString stringWithFormat:@"sessionTab-%d", index];
        QBuffer icon;
        icon.open(QIODevice::WriteOnly);
        sessionTabs->tabIcon(index).pixmap(14, 14).save(&icon, "PNG");
        button.image = [[NSImage alloc] initWithData:[NSData dataWithBytes:icon.data().constData()
            length:icon.data().size()]];
        button.image.size = NSMakeSize(14, 14);
        button.imagePosition = NSImageLeft;
        [tab addSubview:button];
        auto *close = [NSButton buttonWithImage:symbolImage(@"xmark", NSImageNameStopProgressTemplate)
            target:self action:@selector(closeSessionTab:)];
        close.frame = NSMakeRect(120, 4, 22, 20);
        close.bordered = NO;
        close.tag = index;
        close.toolTip = @"关闭选项卡及其所有分屏";
        close.accessibilityIdentifier = [NSString stringWithFormat:@"sessionTabClose-%d", index];
        [tab addSubview:close];
        // Keep the existing tab context actions available on the native tabs.
        auto *sourceMenu = sessionTabs->window()->findChild<QMenu *>(QStringLiteral("terminalTabMenu"));
        if (sourceMenu) {
            auto *menu = [[NSMenu alloc] initWithTitle:@"会话操作"];
            menu.delegate = self;
            menu.autoenablesItems = NO;
            for (int actionIndex = 0; actionIndex < sourceMenu->actions().size(); ++actionIndex) {
                auto *action = sourceMenu->actions().at(actionIndex);
                if (action->isSeparator()) { [menu addItem:NSMenuItem.separatorItem]; continue; }
                auto *item = [[NSMenuItem alloc] initWithTitle:action->text().toNSString()
                    action:@selector(sessionTabMenuAction:) keyEquivalent:@""];
                item.target = self;
                item.tag = index * 100 + actionIndex;
                [menu addItem:item];
            }
            button.menu = menu;
        }
        [self.tabsDocument addSubview:tab];
    }
    self.addButton.frame = NSMakeRect(count * 148, 2, 28, 24);
    [self.tabsDocument addSubview:self.addButton];
    self.tabsDocument.frame = NSMakeRect(0, 0, count * 148 + 30, 28);
    [self resizeSessionTabs];
    const int selected = sessionTabs->currentIndex();
    if (selected >= 0 && !managementActive) [self.tabsDocument scrollRectToVisible:NSMakeRect(selected * 148, 0, 148, 28)];
}

- (void)addConnection:(id)sender
{
    (void)sender;
    [self.addPopover close];
    [self.addPopover showRelativeToRect:self.addButton.bounds ofView:self.addButton preferredEdge:NSRectEdgeMinY];
}

- (void)openSavedConnection:(id)sender
{
    (void)sender;
    [self.addPopover close];
    if (addConnectionHandler) addConnectionHandler();
}

- (void)openServerManager:(id)sender
{
    (void)sender;
    [self.addPopover close];
    if (serverManagerHandler) serverManagerHandler();
}

- (void)toggleMonitor:(id)sender
{
    (void)sender;
    if (monitorHandler) monitorHandler();
}

- (void)openLocalTerminal:(id)sender
{
    (void)sender;
    [self.addPopover close];
    if (localTerminalHandler) localTerminalHandler();
}

- (void)openSettings:(id)sender
{
    (void)sender;
    if (settingsHandler) settingsHandler();
}

- (void)showThemeMenu:(id)sender
{
    auto *button = (NSButton *)sender;
    [self.themeMenu popUpMenuPositioningItem:nil
        atLocation:NSMakePoint(0, button.bounds.size.height + 2) inView:button];
}

- (void)selectTheme:(id)sender
{
    auto *item = (NSMenuItem *)sender;
    if (themeHandler) themeHandler(static_cast<int>(item.tag));
}
@end

namespace noxshell::ui {

void applyMacApplicationAppearance(int themeMode)
{
    NSAppearance *appearance = themeMode == 1
        ? [NSAppearance appearanceNamed:NSAppearanceNameAqua]
        : themeMode == 2 ? [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua] : nil;
    if (NSApp.appearance != appearance) NSApp.appearance = appearance;
}

bool installMacTitleBarControls(QMainWindow *window,
    std::function<void()> addConnection,
    std::function<void()> openServerManager,
    std::function<void()> openLocalTerminal,
    std::function<void()> toggleMonitor,
    std::function<void()> openTerminalSettings,
    std::function<void(int)> selectTheme,
    int themeMode)
{
    NSWindow *native = nativeWindow(window);
    if (!native) return false;
    if (objc_getAssociatedObject(native, &kTitleBarControlsKey)) return true;

    auto *bridge = [[NoxShellTitleBarControlsBridge alloc] init];
    bridge.window = native;
    bridge->addConnectionHandler = std::move(addConnection);
    bridge->serverManagerHandler = std::move(openServerManager);
    bridge->localTerminalHandler = std::move(openLocalTerminal);
    bridge->monitorHandler = std::move(toggleMonitor);
    bridge->settingsHandler = std::move(openTerminalSettings);
    bridge->themeHandler = std::move(selectTheme);

    auto makeButton = [](NSImage *image, id target, SEL action) {
        auto *button = [[NSButton alloc] initWithFrame:NSMakeRect(0, 0, 28, 24)];
        button.image = image;
        button.imagePosition = NSImageOnly;
        button.bordered = NO;
        button.bezelStyle = NSBezelStyleInline;
        button.target = target;
        button.action = action;
        button.translatesAutoresizingMaskIntoConstraints = NO;
        [button.widthAnchor constraintEqualToConstant:28.0].active = YES;
        [button.heightAnchor constraintEqualToConstant:24.0].active = YES;
        return button;
    };
    bridge.addButton = makeButton(symbolImage(@"plus", NSImageNameAddTemplate),
        bridge, @selector(addConnection:));
    bridge.addButton.accessibilityIdentifier = @"newConnectionButton";
    bridge.addButton.toolTip = @"打开会话";
    bridge.addButton.accessibilityLabel = bridge.addButton.toolTip;
    auto *menuStack = [[NSStackView alloc] initWithFrame:NSMakeRect(0, 0, 176, 76)];
    menuStack.orientation = NSUserInterfaceLayoutOrientationVertical;
    menuStack.alignment = NSLayoutAttributeLeading;
    menuStack.spacing = 4;
    menuStack.edgeInsets = NSEdgeInsetsMake(8, 8, 8, 8);
    const auto addMenuButton = [bridge, menuStack](NSString *title, SEL action) {
        auto *button = [NSButton buttonWithTitle:title target:bridge action:action];
        button.bordered = NO;
        button.accessibilityIdentifier = action == @selector(openLocalTerminal:)
            ? @"localTerminalAction" : @"openSavedConnectionAction";
        button.alignment = NSTextAlignmentLeft;
        [button.widthAnchor constraintEqualToConstant:160].active = YES;
        [button.heightAnchor constraintEqualToConstant:28].active = YES;
        [menuStack addArrangedSubview:button];
    };
    addMenuButton(@"本地终端", @selector(openLocalTerminal:));
    addMenuButton(@"连接服务器…", @selector(openSavedConnection:));
    auto *menuController = [[NSViewController alloc] init];
    menuController.view = menuStack;
    bridge.addPopover = [[NSPopover alloc] init];
    bridge.addPopover.contentViewController = menuController;
    bridge.addPopover.contentSize = NSMakeSize(176, 76);
    bridge.addPopover.behavior = NSPopoverBehaviorTransient;
    bridge.addPopover.animates = NO;
    bridge.monitorButton = makeButton(symbolImage(@"rectangle.split.3x1", NSImageNameColumnViewTemplate),
        bridge, @selector(toggleMonitor:));
    bridge.monitorButton.accessibilityIdentifier = @"monitorToggleButton";
    bridge.settingsButton = makeButton(symbolImage(@"gearshape", NSImageNameActionTemplate),
        bridge, @selector(openSettings:));
    bridge.settingsButton.accessibilityIdentifier = @"settingsButton";
    bridge.settingsButton.toolTip = @"设置";
    bridge.settingsButton.accessibilityLabel = bridge.settingsButton.toolTip;
    bridge.themeButton = makeButton(symbolImage(@"circle.lefthalf.filled", NSImageNameColorPanel),
        bridge, @selector(showThemeMenu:));
    bridge.themeButton.accessibilityIdentifier = @"themeModeButton";
    bridge.themeButton.toolTip = @"界面外观";
    bridge.themeButton.accessibilityLabel = bridge.themeButton.toolTip;
    bridge.themeMenu = [[NSMenu alloc] initWithTitle:@"界面外观"];
    const NSArray<NSString *> *themeTitles = @[@"跟随系统", @"亮色模式", @"暗色模式"];
    for (NSInteger index = 0; index < themeTitles.count; ++index) {
        auto *item = [[NSMenuItem alloc] initWithTitle:themeTitles[index]
            action:@selector(selectTheme:) keyEquivalent:@""];
        item.target = bridge;
        item.tag = index;
        [bridge.themeMenu addItem:item];
    }

    auto *stack = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 62, 28)];
    bridge.addButton.translatesAutoresizingMaskIntoConstraints = YES;
    bridge.managementButton = [NSButton buttonWithImage:symbolImage(@"house", NSImageNameHomeTemplate)
        target:bridge action:@selector(openServerManager:)];
    bridge.managementButton.title = @"";
    bridge.managementButton.frame = NSMakeRect(0, 2, 30, 24);
    bridge.managementButton.bordered = NO;
    bridge.managementButton.image.size = NSMakeSize(16, 16);
    bridge.managementButton.imagePosition = NSImageOnly;
    bridge.managementButton.accessibilityIdentifier = @"connectionManagerTab";
    bridge.managementButton.accessibilityLabel = @"连接管理";
    bridge.managementButton.toolTip = @"连接管理 · 服务器、凭据与访问历史";
    [stack addSubview:bridge.managementButton];
    bridge.tabsScroll = [[NSScrollView alloc] initWithFrame:NSMakeRect(32, 0, 30, 28)];
    bridge.tabsScroll.drawsBackground = NO;
    bridge.tabsScroll.hasHorizontalScroller = YES;
    bridge.tabsScroll.autohidesScrollers = YES;
    bridge.tabsScroll.scrollerStyle = NSScrollerStyleOverlay;
    bridge.tabsScroll.hidden = NO;
    bridge.tabsDocument = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 0, 28)];
    bridge.tabsScroll.documentView = bridge.tabsDocument;
    [stack addSubview:bridge.tabsScroll];
    auto *leftController = [[NSTitlebarAccessoryViewController alloc] init];
    leftController.layoutAttribute = NSLayoutAttributeLeft;
    leftController.view = stack;
    bridge.leftController = leftController;
    [native addTitlebarAccessoryViewController:leftController];

    auto *rightStack = [[NSStackView alloc] initWithFrame:NSMakeRect(0, 0, 92, 28)];
    rightStack.orientation = NSUserInterfaceLayoutOrientationHorizontal;
    rightStack.alignment = NSLayoutAttributeCenterY;
    rightStack.spacing = 2.0;
    [rightStack addArrangedSubview:bridge.monitorButton];
    [rightStack addArrangedSubview:bridge.themeButton];
    [rightStack addArrangedSubview:bridge.settingsButton];
    auto *rightController = [[NSTitlebarAccessoryViewController alloc] init];
    rightController.layoutAttribute = NSLayoutAttributeRight;
    rightController.view = rightStack;
    bridge.rightController = rightController;
    [native addTitlebarAccessoryViewController:rightController];
    objc_setAssociatedObject(native, &kTitleBarControlsKey, bridge, OBJC_ASSOCIATION_RETAIN_NONATOMIC);

    __weak NoxShellTitleBarControlsBridge *weakBridge = bridge;
    bridge.resizeObserver = [NSNotificationCenter.defaultCenter addObserverForName:NSWindowDidResizeNotification
        object:native queue:nil usingBlock:^(NSNotification *) {
            NoxShellTitleBarControlsBridge *controls = weakBridge;
            if (controls && controls->sessionTabs && controls->sessionTabs->count() > 0) [controls resizeSessionTabs];
        }];
    updateMacTitleBarControls(window, false, themeMode);
    return true;
}

void updateMacTitleBarSessionTabs(QMainWindow *window, QTabBar *tabs)
{
    NSWindow *native = nativeWindow(window);
    auto *bridge = native ? (NoxShellTitleBarControlsBridge *)objc_getAssociatedObject(native, &kTitleBarControlsKey) : nil;
    if (!bridge) return;
    bridge->sessionTabs = tabs;
    [bridge rebuildSessionTabs];
}

void updateMacTitleBarControls(QMainWindow *window, bool monitorVisible, int themeMode)
{
    NSWindow *native = nativeWindow(window);
    auto *bridge = native ? (NoxShellTitleBarControlsBridge *)objc_getAssociatedObject(native, &kTitleBarControlsKey) : nil;
    if (!bridge) return;

    bridge.monitorButton.toolTip = monitorVisible ? @"隐藏实时监控栏" : @"显示实时监控栏";
    bridge.monitorButton.accessibilityLabel = bridge.monitorButton.toolTip;
    bridge.monitorButton.contentTintColor = monitorVisible ? NSColor.labelColor : NSColor.secondaryLabelColor;
    for (NSMenuItem *item in bridge.themeMenu.itemArray) {
        item.state = item.tag == themeMode ? NSControlStateValueOn : NSControlStateValueOff;
    }
    const NSArray<NSString *> *themeNames = @[@"跟随系统", @"亮色模式", @"暗色模式"];
    if (themeMode >= 0 && themeMode < static_cast<int>(themeNames.count)) {
        bridge.themeButton.toolTip = [@"界面外观：" stringByAppendingString:themeNames[themeMode]];
        bridge.themeButton.accessibilityLabel = bridge.themeButton.toolTip;
    }
    [bridge rebuildSessionTabs];
    native.appearance = themeMode == 1
        ? [NSAppearance appearanceNamed:NSAppearanceNameAqua]
        : themeMode == 2 ? [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua] : nil;
}

} // namespace noxshell::ui
