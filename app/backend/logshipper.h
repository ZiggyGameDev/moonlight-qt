#pragma once

// moonlight-fixed: stream this client's log to the host, so connection problems seen on a
// laptop can be read on the gaming PC. The receiver is built into moonlight-fixed Sunshine
// (src/client_logs.cpp, TCP port 48100) and writes one file per client process under
// Sunshine's config\client_logs\<client name>\.
//
// Every log line is queued (up to a cap) until a host accepts it, so lines written before
// the connection, or during a network drop, still arrive. Which hosts it tries, in order:
//   1. MOONLIGHT_LOG_SERVER (host[:port]) from the environment, if set
//   2. the host of the stream in progress (preferTarget(), called by Session)
//   3. every address of every paired host in Moonlight's settings
// Plain upstream Sunshine has no receiver: the connection is refused and lines are simply
// dropped once the queue is full. Shipping never blocks the logging thread.

#include <QString>
#include <QStringList>

namespace LogShipper {

// Queue one (already redacted) log message. Safe from any thread, before or after start().
void enqueue(const QString& message);

// Read targets from settings and start the sender thread. Call once, on the main thread,
// after the QSettings organization/app names (and portable mode) are set up.
void start();

// Put this address at the front of the target list and reconnect to it if it isn't the
// current one. Called with the address of the host a stream starts with.
void preferTarget(const QString& address);

// Flush what's queued (best effort, waits at most timeoutMs) and stop the sender.
void stop(int timeoutMs = 1500);

}
