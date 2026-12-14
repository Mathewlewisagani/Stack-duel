Recommendations for what the stack duel game should do:

Stack duel - It is a two-player stacking game written in C. The goal is to stack as many blocks as you can to get more points than your opponent. With each block stacked you get 1 points. Each time you stack a block inaccurately, or misaligned part of the block chips off and the block becomes smaller with each inaccurate stacking. 

HoW It plays:

- The screen is spl.it in half with player 1 on the left and player 2 on the right
- Each player has a slab sliding backand forth above their tower and spacebar drops it (use A if using the gamepad)

- Any overhang is cut off so the next slab is only as wide as the overlap with the slab right below it. 

- Any perfectly aligned drop makes the opponent's next slab faster
- The first player to miss completely loses and start/enter begins a new game


Where we currently are:



Added stuff:

- Previously game ends but winner was not being evaluated on score. Added a score evaluation logic and print message; highest score wins and displays Player x win!


