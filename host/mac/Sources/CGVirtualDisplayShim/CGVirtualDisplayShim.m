#import "CGVirtualDisplayShim.h"
#import <objc/runtime.h>

// Local protocols declaring the selectors of CoreGraphics' private CGVirtualDisplay classes.
// Objects are always allocated via NSClassFromString so there are no link-time references to
// private symbols; every selector is checked with respondsToSelector: before invocation.

@protocol DreamaCGVirtualDisplayDescriptorProto <NSObject>
@optional
@property (nonatomic, strong) dispatch_queue_t queue;
@property (nonatomic, copy) NSString *name;
@property (nonatomic, assign) unsigned int maxPixelsWide;
@property (nonatomic, assign) unsigned int maxPixelsHigh;
@property (nonatomic, assign) CGSize sizeInMillimeters;
@property (nonatomic, assign) unsigned int serialNum;
@property (nonatomic, assign) unsigned int productID;
@property (nonatomic, assign) unsigned int vendorID;
@property (nonatomic, assign) CGPoint redPrimary;
@property (nonatomic, assign) CGPoint greenPrimary;
@property (nonatomic, assign) CGPoint bluePrimary;
@property (nonatomic, assign) CGPoint whitePoint;
@property (nonatomic, copy) void (^terminationHandler)(id display, id error);
@end

@protocol DreamaCGVirtualDisplayModeProto <NSObject>
@optional
- (instancetype)initWithWidth:(unsigned int)width
                       height:(unsigned int)height
                  refreshRate:(double)refreshRate;
@end

@protocol DreamaCGVirtualDisplaySettingsProto <NSObject>
@optional
@property (nonatomic, assign) unsigned int hiDPI;
@property (nonatomic, copy) NSArray *modes;
@end

@protocol DreamaCGVirtualDisplayProto <NSObject>
@optional
- (nullable instancetype)initWithDescriptor:(id)descriptor;
@property (nonatomic, readonly) CGDirectDisplayID displayID;
- (BOOL)applySettings:(id)settings;
@end

@implementation DreamaVirtualDisplayModeSpec

- (instancetype)initWithWidth:(uint32_t)width
                       height:(uint32_t)height
                  refreshRate:(double)refreshRate {
    self = [super init];
    if (self) {
        _width = width;
        _height = height;
        _refreshRate = refreshRate;
    }
    return self;
}

@end

@implementation DreamaVirtualDisplayBox {
    id _display;
    CGDirectDisplayID _displayID;
    NSLock *_lock;
}

- (instancetype)initWithDisplay:(id)display displayID:(CGDirectDisplayID)displayID {
    self = [super init];
    if (self) {
        _display = display;
        _displayID = displayID;
        _lock = [[NSLock alloc] init];
    }
    return self;
}

- (CGDirectDisplayID)displayID {
    return _displayID;
}

- (void)invalidate {
    [_lock lock];
    id toRelease = _display;
    _display = nil;
    [_lock unlock];
    // Releasing the CGVirtualDisplay instance outside the lock destroys the display in WindowServer.
    (void)toRelease;
}

- (void)dealloc {
    [self invalidate];
}

@end

@implementation DreamaCGVirtualDisplayShim

+ (BOOL)isAvailable {
    Class descCls = NSClassFromString(@"CGVirtualDisplayDescriptor");
    Class modeCls = NSClassFromString(@"CGVirtualDisplayMode");
    Class settingsCls = NSClassFromString(@"CGVirtualDisplaySettings");
    Class displayCls = NSClassFromString(@"CGVirtualDisplay");
    if (!descCls || !modeCls || !settingsCls || !displayCls) {
        return NO;
    }
    if (![modeCls instancesRespondToSelector:@selector(initWithWidth:height:refreshRate:)]) {
        return NO;
    }
    if (![displayCls instancesRespondToSelector:@selector(initWithDescriptor:)] ||
        ![displayCls instancesRespondToSelector:@selector(displayID)] ||
        ![displayCls instancesRespondToSelector:@selector(applySettings:)]) {
        return NO;
    }
    if (![settingsCls instancesRespondToSelector:@selector(setHiDPI:)] ||
        ![settingsCls instancesRespondToSelector:@selector(setModes:)]) {
        return NO;
    }
    if (![descCls instancesRespondToSelector:@selector(setName:)] ||
        ![descCls instancesRespondToSelector:@selector(setMaxPixelsWide:)] ||
        ![descCls instancesRespondToSelector:@selector(setMaxPixelsHigh:)]) {
        return NO;
    }
    return YES;
}

+ (nullable DreamaVirtualDisplayBox *)createDisplayWithName:(NSString *)name
                                              maxPixelsWide:(uint32_t)maxPixelsWide
                                              maxPixelsHigh:(uint32_t)maxPixelsHigh
                                                   vendorID:(uint32_t)vendorID
                                                  productID:(uint32_t)productID
                                                  serialNum:(uint32_t)serialNum
                                                      hiDPI:(BOOL)hiDPI
                                                      modes:(NSArray<DreamaVirtualDisplayModeSpec *> *)modes
                                                      queue:(dispatch_queue_t)queue
                                         terminationHandler:(void (^ _Nullable)(void))terminationHandler {
    if (![self isAvailable] || modes.count == 0) {
        return nil;
    }

    Class descCls = NSClassFromString(@"CGVirtualDisplayDescriptor");
    Class modeCls = NSClassFromString(@"CGVirtualDisplayMode");
    Class settingsCls = NSClassFromString(@"CGVirtualDisplaySettings");
    Class displayCls = NSClassFromString(@"CGVirtualDisplay");

    id<DreamaCGVirtualDisplayDescriptorProto> desc = [[descCls alloc] init];
    if (!desc) {
        return nil;
    }
    desc.name = name;
    desc.maxPixelsWide = maxPixelsWide;
    desc.maxPixelsHigh = maxPixelsHigh;
    // Physical size equivalent to a 27-inch 16:9 monitor (~597 x 336 mm) so macOS scales fonts sensibly.
    if ([desc respondsToSelector:@selector(setSizeInMillimeters:)]) {
        desc.sizeInMillimeters = CGSizeMake(597.0, 336.0);
    }
    if ([desc respondsToSelector:@selector(setVendorID:)]) {
        desc.vendorID = vendorID;
    }
    if ([desc respondsToSelector:@selector(setProductID:)]) {
        desc.productID = productID;
    }
    if ([desc respondsToSelector:@selector(setSerialNum:)]) {
        desc.serialNum = serialNum;
    }
    if ([desc respondsToSelector:@selector(setQueue:)]) {
        desc.queue = queue;
    }
    if ([desc respondsToSelector:@selector(setRedPrimary:)]) {
        desc.redPrimary = CGPointMake(0.64, 0.33);
        desc.greenPrimary = CGPointMake(0.30, 0.60);
        desc.bluePrimary = CGPointMake(0.15, 0.06);
        desc.whitePoint = CGPointMake(0.3127, 0.3290);
    }
    if (terminationHandler && [desc respondsToSelector:@selector(setTerminationHandler:)]) {
        void (^copied)(void) = [terminationHandler copy];
        desc.terminationHandler = ^(id _UNUSED_disp, id _UNUSED_err) {
            copied();
        };
    }

    NSMutableArray *cgModes = [NSMutableArray arrayWithCapacity:modes.count];
    for (DreamaVirtualDisplayModeSpec *spec in modes) {
        id<DreamaCGVirtualDisplayModeProto> mode =
            [[modeCls alloc] initWithWidth:spec.width height:spec.height refreshRate:spec.refreshRate];
        if (mode) {
            [cgModes addObject:mode];
        }
    }
    if (cgModes.count == 0) {
        return nil;
    }

    id<DreamaCGVirtualDisplaySettingsProto> settings = [[settingsCls alloc] init];
    if (!settings) {
        return nil;
    }
    settings.hiDPI = hiDPI ? 1u : 0u;
    settings.modes = cgModes;

    id<DreamaCGVirtualDisplayProto> display = [[displayCls alloc] initWithDescriptor:desc];
    if (!display) {
        return nil;
    }
    CGDirectDisplayID displayID = display.displayID;
    if (displayID == kCGNullDirectDisplay) {
        return nil;
    }
    if (![display applySettings:settings]) {
        return nil;
    }
    return [[DreamaVirtualDisplayBox alloc] initWithDisplay:display displayID:displayID];
}

@end
