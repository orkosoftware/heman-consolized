// iOS: the first-start screen. The player picks their own APK, game data and (optionally) a title song. Files that were
// put in the app's folder in the Files app are found by themselves, for devices where the file chooser does not work.
#import <UIKit/UIKit.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
#include "rt.h"
#include "setup.h"
#include <atomic>

namespace fs = std::filesystem;

std::string setup::documents_dir() {
    NSString* d = NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES).firstObject;
    return std::string(d.fileSystemRepresentation) + "/";
}

namespace {
enum { APK, OBB, SONG, ROWS };
NSString* const TITLES[] = {@"Game APK", @"Game data", @"Title music (optional)"};
NSString* const HINTS[] = {@"He-Man 1.0.3 (.apk)", @"The .obb file that goes with it", @"Your own song for the title screen"};
const char* const SONG_TYPES[] = {"mp3", "m4a", "wav", "flac"};
UIColor* rgb(int r, int g, int b) { return [UIColor colorWithRed:r / 255.0 green:g / 255.0 blue:b / 255.0 alpha:1]; }
NSString* ns(const std::string& s) { return [NSString stringWithUTF8String:s.c_str()] ?: @""; }
std::atomic<float> g_progress{0};
}

@interface HMGradient : UIView
@end
@implementation HMGradient
+ (Class)layerClass { return [CAGradientLayer class]; }
@end

@interface HMSetup : UIViewController <UIDocumentPickerDelegate>
@property(nonatomic) BOOL done;
@end

@implementation HMSetup {
    std::string _dir, _picked[ROWS];
    BOOL _ok[ROWS], _mine[ROWS];  // _mine: a copy the chooser made for us, deleted after use
    BOOL _busy;
    int _choosing;
    UILabel *_note[ROWS], *_message;
    UIButton *_choose[ROWS], *_start;
    UIProgressView* _bar;
    NSTimer* _tick;
}

- (instancetype)initWithDir:(const std::string&)dir {
    if ((self = [super initWithNibName:nil bundle:nil])) _dir = dir;
    return self;
}
- (UIInterfaceOrientationMask)supportedInterfaceOrientations { return UIInterfaceOrientationMaskLandscape; }
- (BOOL)prefersStatusBarHidden { return YES; }

- (UILabel*)text:(NSString*)s size:(CGFloat)size color:(UIColor*)color bold:(BOOL)bold {
    UILabel* l = [UILabel new];
    l.text = s;
    l.textColor = color;
    l.font = bold ? [UIFont boldSystemFontOfSize:size] : [UIFont systemFontOfSize:size];
    l.numberOfLines = 0;
    return l;
}
- (UIButton*)button:(NSString*)title width:(CGFloat)w action:(SEL)action {
    UIButton* b = [UIButton buttonWithType:UIButtonTypeCustom];
    [b setTitle:title forState:UIControlStateNormal];
    [b setTitleColor:rgb(110, 122, 150) forState:UIControlStateDisabled];
    b.titleLabel.font = [UIFont systemFontOfSize:16 weight:UIFontWeightMedium];
    b.layer.cornerRadius = 8;
    [b addTarget:self action:action forControlEvents:UIControlEventTouchUpInside];
    [b.widthAnchor constraintEqualToConstant:w].active = YES;
    [b.heightAnchor constraintEqualToConstant:44].active = YES;
    return b;
}
- (UIStackView*)stack:(NSArray<UIView*>*)views vertical:(BOOL)v spacing:(CGFloat)gap {
    UIStackView* s = [[UIStackView alloc] initWithArrangedSubviews:views];
    s.axis = v ? UILayoutConstraintAxisVertical : UILayoutConstraintAxisHorizontal;
    s.spacing = gap;
    if (!v) s.alignment = UIStackViewAlignmentCenter;
    return s;
}
- (UIView*)row:(int)k {
    _note[k] = [self text:HINTS[k] size:13 color:rgb(150, 164, 196) bold:NO];
    _choose[k] = [self button:@"Choose..." width:120 action:@selector(choose:)];
    _choose[k].tag = k;
    UIStackView* words = [self stack:@[ [self text:TITLES[k] size:17 color:UIColor.whiteColor bold:YES], _note[k] ] vertical:YES spacing:2];
    return [self stack:@[ words, _choose[k] ] vertical:NO spacing:12];
}
- (UIView*)box:(NSArray<UIView*>*)rows {
    UIStackView* s = [self stack:rows vertical:YES spacing:10];
    s.layoutMarginsRelativeArrangement = YES;
    s.layoutMargins = UIEdgeInsetsMake(9, 16, 9, 12);
    s.backgroundColor = rgb(34, 46, 78);
    s.layer.cornerRadius = 8;
    s.layer.borderWidth = 1;
    s.layer.borderColor = rgb(56, 74, 114).CGColor;
    return s;
}

- (void)viewDidLoad {
    [super viewDidLoad];
    HMGradient* back = [[HMGradient alloc] initWithFrame:self.view.bounds];
    ((CAGradientLayer*)back.layer).colors = @[ (id)rgb(40, 32, 78).CGColor, (id)rgb(18, 26, 48).CGColor ];
    back.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    [self.view addSubview:back];

    UIView* head = [self stack:@[ [self text:@"He-Man" size:24 color:rgb(255, 214, 92) bold:YES],
                                  [self text:@"The Most Powerful Game in the Universe - Consolized" size:14 color:rgb(205, 214, 236) bold:NO] ]
                      vertical:YES spacing:0];
    UIView* files = [self box:@[ [self row:APK], [self row:OBB] ]];
    UIView* music = [self box:@[ [self row:SONG] ]];
    _message = [self text:@"" size:13 color:rgb(150, 164, 196) bold:NO];
    _bar = [[UIProgressView alloc] initWithProgressViewStyle:UIProgressViewStyleDefault];
    _bar.progressTintColor = rgb(34, 160, 150);
    _bar.hidden = YES;
    _start = [self button:@"Install and play" width:180 action:@selector(go)];
    UIView* foot = [self stack:@[ [self stack:@[ _message, _bar ] vertical:YES spacing:6], _start ] vertical:NO spacing:16];
    UIStackView* page = [self stack:@[ head, files, music, foot ] vertical:YES spacing:10];
    page.translatesAutoresizingMaskIntoConstraints = NO;

    UIScrollView* scroll = [[UIScrollView alloc] initWithFrame:self.view.bounds];
    scroll.autoresizingMask = back.autoresizingMask;
    [self.view addSubview:scroll];
    [scroll addSubview:page];
    UILayoutGuide *in = scroll.contentLayoutGuide, *out = scroll.frameLayoutGuide, *safe = self.view.safeAreaLayoutGuide;
    NSLayoutConstraint* full = [page.widthAnchor constraintEqualToAnchor:safe.widthAnchor constant:-40];
    full.priority = UILayoutPriorityDefaultHigh;
    [NSLayoutConstraint activateConstraints:@[
        [page.topAnchor constraintEqualToAnchor:in.topAnchor constant:12],
        [page.bottomAnchor constraintEqualToAnchor:in.bottomAnchor constant:-12],
        [page.centerXAnchor constraintEqualToAnchor:out.centerXAnchor],
        [in.widthAnchor constraintEqualToAnchor:out.widthAnchor],
        [page.widthAnchor constraintLessThanOrEqualToConstant:820], full
    ]];
    [self refresh];
    [self lookInDocuments];
}

- (void)refresh {
    for (int k = 0; k < ROWS; k++) {
        [_choose[k] setTitle:_ok[k] ? @"Change..." : @"Choose..." forState:UIControlStateNormal];
        _choose[k].enabled = !_busy;
        _choose[k].backgroundColor = _busy ? rgb(38, 48, 74) : _ok[k] ? rgb(52, 72, 112) : rgb(34, 160, 150);
    }
    _start.enabled = !_busy && _ok[APK] && _ok[OBB];
    _start.backgroundColor = _start.enabled ? rgb(34, 160, 150) : rgb(38, 48, 74);
}
- (void)say:(int)k good:(BOOL)good text:(NSString*)s {
    _note[k].text = [(good ? @"\u2713  " : @"\u2717  ") stringByAppendingString:s];
    _note[k].textColor = good ? rgb(130, 230, 150) : rgb(255, 150, 140);
}
- (void)busy:(BOOL)on text:(NSString*)s {
    _busy = on;
    _message.text = s;
    _message.textColor = rgb(150, 164, 196);
    [self refresh];
}

- (void)choose:(UIButton*)b {
    _choosing = (int)b.tag;
    UIDocumentPickerViewController* p = [[UIDocumentPickerViewController alloc]
        initForOpeningContentTypes:_choosing == SONG ? @[ UTTypeAudio ] : @[ UTTypeItem ] asCopy:YES];
    p.delegate = self;
    [self presentViewController:p animated:YES completion:nil];
}
- (void)documentPicker:(UIDocumentPickerViewController*)p didPickDocumentsAtURLs:(NSArray<NSURL*>*)urls {
    if (urls.count) [self take:_choosing path:urls.firstObject.fileSystemRepresentation mine:YES];
}

- (void)forget:(int)k {
    std::error_code ec;
    if (_mine[k] && !_picked[k].empty()) fs::remove(fs::u8path(_picked[k]), ec);
    _picked[k].clear();
    _mine[k] = NO;
}
- (void)take:(int)k path:(std::string)path mine:(BOOL)mine {
    std::string name = fs::u8path(path).filename().u8string();
    [self busy:YES text:k == OBB ? @"Checking the game data..." : [NSString stringWithFormat:@"Checking %@...", ns(name)]];
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        setup::Check c{false, ""};
        if (k == SONG) c = [HMSetup song:path];
        else c = k == APK ? setup::check_apk(path) : setup::check_obb(path);
        const bool good = c.ok;
        NSString* m = ns(c.message);
        dispatch_async(dispatch_get_main_queue(), ^{
            [self forget:k];
            if (good && k != SONG) { self->_picked[k] = path; self->_mine[k] = mine; }
            else if (mine) { std::error_code ec; fs::remove(fs::u8path(path), ec); }
            self->_ok[k] = good;
            [self say:k good:good text:good ? [NSString stringWithFormat:@"%@  -  %@", m, ns(name)] : m];
            [self busy:NO text:@""];
        });
    });
}
+ (setup::Check)song:(const std::string&)path {
    std::string ext = fs::u8path(path).extension().u8string();
    for (auto& ch : ext) ch = (char)tolower((unsigned char)ch);
    if (!ext.empty()) ext.erase(0, 1);
    bool known = false;
    for (auto* e : SONG_TYPES) known |= ext == e;
    if (!known) return {false, "Pick an MP3, M4A, WAV or FLAC file"};
    std::error_code ec;
    std::string base = setup::documents_dir() + "alt_title_theme.";
    for (auto* e : SONG_TYPES) fs::remove(fs::u8path(base + e), ec);
    fs::copy_file(fs::u8path(path), fs::u8path(base + ext), fs::copy_options::overwrite_existing, ec);
    if (ec) return {false, "Could not copy this file. Is there enough free space?"};
    return {true, "Ready"};
}
- (void)lookInDocuments {
    std::error_code ec;
    bool any = false, song = false;
    for (auto& f : fs::directory_iterator(fs::u8path(setup::documents_dir()), ec)) {
        std::string e = f.path().extension().u8string();
        any |= e == ".apk" || e == ".obb" || f.is_directory(ec);
        song |= f.path().stem().u8string() == "alt_title_theme";
    }
    if (song) { _ok[SONG] = YES; [self say:SONG good:YES text:@"Ready"]; }
    if (!any) { [self refresh]; return; }
    [self busy:YES text:@"Checking the files in the app's folder..."];
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        setup::Found f;
        std::string why;
        setup::find_copy(setup::documents_dir(), f, why);
        std::string apk = f.apk, obb = f.obb;
        dispatch_async(dispatch_get_main_queue(), ^{
            if (!apk.empty()) { self->_picked[APK] = apk; self->_ok[APK] = YES; [self say:APK good:YES text:@"He-Man 1.0.3  -  from the app's folder"]; }
            if (!obb.empty()) { self->_picked[OBB] = obb; self->_ok[OBB] = YES; [self say:OBB good:YES text:@"He-Man's game data  -  from the app's folder"]; }
            [self busy:NO text:@""];
        });
    });
}

- (void)go {
    [self busy:YES text:@"Installing..."];
    g_progress = 0;
    _bar.progress = 0;
    _bar.hidden = NO;
    __weak HMSetup* me = self;
    _tick = [NSTimer scheduledTimerWithTimeInterval:0.1 repeats:YES block:^(NSTimer*) { HMSetup* s = me; if (s) s->_bar.progress = g_progress; }];
    setup::Found f;
    f.apk = _picked[APK];
    f.obb = _picked[OBB];
    std::string dir = _dir;
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        std::string err;
        const bool good = setup::install(f, dir, [](float p) { g_progress = p; }, err);
        NSString* m = ns(err.empty() ? "Setup failed." : err);
        dispatch_async(dispatch_get_main_queue(), ^{
            [self->_tick invalidate];
            self->_bar.hidden = YES;
            [self busy:NO text:good ? @"" : m];
            if (!good) { self->_message.textColor = rgb(255, 150, 140); return; }
            [self forget:APK];
            [self forget:OBB];
            // half a gigabyte that the player can install again: not part of the device's backups
            NSURL* u = [NSURL fileURLWithFileSystemRepresentation:dir.c_str() isDirectory:YES relativeToURL:nil];
            [u setResourceValue:@YES forKey:NSURLIsExcludedFromBackupKey error:nil];
            self.done = YES;
        });
    });
}
@end

bool setup::first_start(const std::string& game_dir) {
    @autoreleasepool {
        UIWindowScene* scene = nil;
        for (UIScene* s in UIApplication.sharedApplication.connectedScenes)
            if ([s isKindOfClass:UIWindowScene.class]) scene = (UIWindowScene*)s;
        UIWindow* w = scene ? [[UIWindow alloc] initWithWindowScene:scene] : [[UIWindow alloc] initWithFrame:UIScreen.mainScreen.bounds];
        HMSetup* v = [[HMSetup alloc] initWithDir:game_dir];
        w.rootViewController = v;
        [w makeKeyAndVisible];
        UIApplication.sharedApplication.idleTimerDisabled = YES;
        while (!v.done)
            @autoreleasepool { [NSRunLoop.currentRunLoop runMode:NSDefaultRunLoopMode beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.1]]; }
        w.hidden = YES;
        w.rootViewController = nil;
        return true;
    }
}
