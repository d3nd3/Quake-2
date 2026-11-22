/*
 * tickpace.h — Q2 in-tree tick_pacing (settle-bug branch testbed)
 */
#ifndef TICKPACE_H
#define TICKPACE_H

void TickPace_Init(void);
void TickPace_QcommonFrame(int msec);
void TickPace_SvFramePre(int *msec);
void TickPace_SvFramePost(int msec);
void TickPace_AutotestBeforeCbuf(void);
void TickPace_AutotestCheck(void);
int TickPace_ConsumeSkipNextSleep(void);
int TickPace_WinLoop(void);

#endif
