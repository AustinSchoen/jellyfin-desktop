#ifndef OPENGLDETECT_H
#define OPENGLDETECT_H

#include <QtGlobal>

void detectOpenGLEarly();
void detectOpenGLLate();

#ifdef Q_OS_WIN
void configureHdrSurfaceFormat();
#endif

#endif // OPENGLDETECT_H
