#include "OSXUtils.h"
#include <QDebug>
#import <Cocoa/Cocoa.h>
#import <QuartzCore/CAMetalLayer.h>

/////////////////////////////////////////////////////////////////////////////////////////
QString OSXUtils::ComputerName()
{
  return QString::fromNSString([[NSHost currentHost] localizedName]);
}

/////////////////////////////////////////////////////////////////////////////////////////
OSStatus OSXUtils::SendAppleEventToSystemProcess(AEEventID eventToSendID)
{
  AEAddressDesc targetDesc;
  static const  ProcessSerialNumber kPSNOfSystemProcess = {0, kSystemProcess };
  AppleEvent    eventReply  = {typeNull, nullptr};
  AppleEvent    eventToSend = {typeNull, nullptr};

  OSStatus status = AECreateDesc(typeProcessSerialNumber,
    &kPSNOfSystemProcess, sizeof(kPSNOfSystemProcess), &targetDesc);

  if (status != noErr)
    return status;

  status = AECreateAppleEvent(kCoreEventClass, eventToSendID,
    &targetDesc, kAutoGenerateReturnID, kAnyTransactionID, &eventToSend);
  AEDisposeDesc(&targetDesc);

  if (status != noErr)
    return status;

  status = AESendMessage(&eventToSend, &eventReply, kAENormalPriority, kAEDefaultTimeout);
  AEDisposeDesc(&eventToSend);

  if (status != noErr)
    return status;

  AEDisposeDesc(&eventReply);

  return status;
}

/////////////////////////////////////////////////////////////////////////////////////////
void OSXUtils::SetCursorVisible(bool visible)
{
  if (visible)
    [NSCursor unhide];
  else
    [NSCursor hide];
}

/////////////////////////////////////////////////////////////////////////////////////////
bool OSXUtils::IsDisplayHdrCapable()
{
  NSScreen* mainScreen = [NSScreen mainScreen];
  if (!mainScreen)
    return false;

  CGFloat maxEDR = [mainScreen maximumExtendedDynamicRangeColorComponentValue];
  qDebug() << "Display maximum EDR value:" << maxEDR;
  return maxEDR > 1.0;
}

/////////////////////////////////////////////////////////////////////////////////////////
bool OSXUtils::EnableEdrOnView(void* nsViewPtr)
{
  if (!nsViewPtr)
  {
    qWarning() << "EnableEdrOnView: null view pointer";
    return false;
  }

  NSView* view = (__bridge NSView*)nsViewPtr;

  // Set the window's color space to extended linear sRGB for EDR output
  if (view.window)
  {
    NSColorSpace* edrColorSpace = [NSColorSpace extendedSRGBColorSpace];
    [view.window setColorSpace:edrColorSpace];
    qInfo() << "EDR: set window color space to extendedSRGB";
  }

  // Try NSOpenGLView path (native OpenGL)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
  if ([view isKindOfClass:[NSOpenGLView class]])
  {
    NSOpenGLView* glView = (NSOpenGLView*)view;
    [glView setWantsExtendedDynamicRangeOpenGLSurface:YES];
    qInfo() << "EDR on OpenGL surface: enabled (NSOpenGLView)";
    return true;
  }
#pragma clang diagnostic pop

  // Try setting wantsExtendedDynamicRangeContent on the view's layer.
  // This property is available on CALayer (not just CAMetalLayer) and works
  // with Qt 6's QNSView which uses a regular layer-backed NSView.
  CALayer* layer = [view layer];
  if (layer)
  {
    layer.wantsExtendedDynamicRangeContent = YES;
    if ([layer isKindOfClass:[CAMetalLayer class]])
      qInfo() << "EDR on layer: enabled (CAMetalLayer)";
    else
      qInfo() << "EDR on layer: enabled (CALayer," << [NSStringFromClass([layer class]) UTF8String] << ")";
    return true;
  }

  // Ensure the view is layer-backed, then try again
  if (![view wantsLayer])
  {
    [view setWantsLayer:YES];
    layer = [view layer];
    if (layer)
    {
      layer.wantsExtendedDynamicRangeContent = YES;
      qInfo() << "EDR on layer: enabled (forced layer-backed," << [NSStringFromClass([layer class]) UTF8String] << ")";
      return true;
    }
  }

  // Walk subviews as last resort
  for (NSView* subview in [view subviews])
  {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    if ([subview isKindOfClass:[NSOpenGLView class]])
    {
      NSOpenGLView* glView = (NSOpenGLView*)subview;
      [glView setWantsExtendedDynamicRangeOpenGLSurface:YES];
      qInfo() << "EDR on OpenGL surface: enabled (subview NSOpenGLView)";
      return true;
    }
#pragma clang diagnostic pop

    CALayer* subLayer = [subview layer];
    if (subLayer)
    {
      subLayer.wantsExtendedDynamicRangeContent = YES;
      qInfo() << "EDR on layer: enabled (subview," << [NSStringFromClass([subLayer class]) UTF8String] << ")";
      return true;
    }
  }

  qWarning() << "EnableEdrOnView: no layer found on view or subviews";
  return false;
}
