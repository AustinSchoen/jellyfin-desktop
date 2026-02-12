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

  // Try NSOpenGLView path (native OpenGL)
  // NSOpenGLView EDR API is deprecated but is the correct path when Qt uses native OpenGL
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

  // Try CAMetalLayer path (ANGLE / Metal backend)
  CALayer* layer = [view layer];
  if (layer && [layer isKindOfClass:[CAMetalLayer class]])
  {
    CAMetalLayer* metalLayer = (CAMetalLayer*)layer;
    metalLayer.wantsExtendedDynamicRangeContent = YES;
    qInfo() << "EDR on Metal layer: enabled (CAMetalLayer)";
    return true;
  }

  // Walk subviews to find an OpenGL or Metal surface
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
    if (subLayer && [subLayer isKindOfClass:[CAMetalLayer class]])
    {
      CAMetalLayer* metalLayer = (CAMetalLayer*)subLayer;
      metalLayer.wantsExtendedDynamicRangeContent = YES;
      qInfo() << "EDR on Metal layer: enabled (subview CAMetalLayer)";
      return true;
    }
  }

  qWarning() << "EnableEdrOnView: no compatible OpenGL or Metal surface found";
  return false;
}
