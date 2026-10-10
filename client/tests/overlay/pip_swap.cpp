#include "../../app/streaming/pipswap.h"
#include <cassert>
#include <iostream>

int main()
{
    BeamPipSwap swap;
    assert(!swap.begin(1, 1, 0)); assert(!swap.begin(0, 2, 0));
    assert(swap.begin(1, 2, 100)); assert(!swap.begin(2, 3, 110));
    assert(swap.mainFinished(3, true) == 0 && swap.busy());
    assert(swap.mainFinished(2, false) == 0 && !swap.busy()); // Main failed: mini stays untouched.
    assert(swap.begin(1, 2, 200)); assert(swap.mainFinished(2, true) == 1);
    swap.command(44);
    assert(!swap.miniFinished(43, true).completed); // Stale helper reply.
    auto reply = swap.miniFinished(44, false);
    assert(reply.completed && reply.rollback == 1 && !swap.busy());
    assert(!swap.miniFinished(44, false).completed); // Duplicate cannot roll back a new choice.
    assert(swap.begin(1, 2, 300)); assert(swap.mainFinished(2, true) == 1);
    swap.command(45); reply = swap.miniFinished(45, true);
    assert(reply.completed && !reply.rollback && !swap.busy());
    assert(swap.begin(2, 1, 400)); assert(swap.mainFinished(1, true) == 2);
    swap.command(46); assert(swap.miniFinished(46, true).completed); // Reverse swap.
    assert(swap.begin(1, 2, 0xfffffff0));
    assert(!swap.expired(1000)); assert(swap.expired(16000)); // SDL tick wrap.
    swap.cancel(); assert(!swap.busy() && !swap.expired(17000));
    assert(!swap.mainFinished(2, true)); // Child was closed while main request was in flight.
    std::cout << "PiP swap: acknowledgements, repeated clicks, rollback, closure and timeout PASS\n";
}
