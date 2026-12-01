#pragma once

#import <CoreGraphics/CoreGraphics.h>
#import <Foundation/Foundation.h>

NS_ASSUME_NONNULL_BEGIN

/// One display mode to register on a CGVirtualDisplay.
@interface DreamaVirtualDisplayModeSpec : NSObject
@property (nonatomic, readonly) uint32_t width;
@property (nonatomic, readonly) uint32_t height;
@property (nonatomic, readonly) double refreshRate;

- (instancetype)initWithWidth:(uint32_t)width
                       height:(uint32_t)height
                  refreshRate:(double)refreshRate;
@end

/// Opaque wrapper around a live private CGVirtualDisplay instance.
/// Calling `-invalidate` or deallocating the wrapper tears down the virtual display.
@interface DreamaVirtualDisplayBox : NSObject
@property (nonatomic, readonly) CGDirectDisplayID displayID;

/// Explicitly releases the underlying CGVirtualDisplay immediately. Safe to call more than once.
- (void)invalidate;
@end

/// Runtime-checked bridge to CoreGraphics' private CGVirtualDisplay API.
/// Uses dynamic NSClassFromString lookup only (zero link-time private symbol references).
@interface DreamaCGVirtualDisplayShim : NSObject

/// YES when all required private CGVirtualDisplay classes and selectors exist in this macOS runtime.
+ (BOOL)isAvailable;

/// Creates and configures a virtual display. Returns nil when the API is unavailable or creation fails.
+ (nullable DreamaVirtualDisplayBox *)createDisplayWithName:(NSString *)name
                                              maxPixelsWide:(uint32_t)maxPixelsWide
                                              maxPixelsHigh:(uint32_t)maxPixelsHigh
                                                   vendorID:(uint32_t)vendorID
                                                  productID:(uint32_t)productID
                                                  serialNum:(uint32_t)serialNum
                                                      hiDPI:(BOOL)hiDPI
                                                      modes:(NSArray<DreamaVirtualDisplayModeSpec *> *)modes
                                                      queue:(dispatch_queue_t)queue
                                         terminationHandler:(void (^ _Nullable)(void))terminationHandler;

@end

NS_ASSUME_NONNULL_END
