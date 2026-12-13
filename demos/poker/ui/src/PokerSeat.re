open PokerTypes;

let initials = name => String.sub(name, 0, min(1, String.length(name)));

/* Adapted from CellarDoor85's CC BY-SA 4.0 Casino Chip.svg.
   See ChipLicense.txt for source, license, and modification notice. */
module ChipStack = {
  let tierClass = amount =>
    if (amount >= 1000) {
      "chip-stack-red";
    } else if (amount >= 500) {
      "chip-stack-orange";
    } else if (amount >= 200) {
      "chip-stack-gold";
    } else if (amount >= 50) {
      "chip-stack-green";
    } else {
      "chip-stack-blue";
    };

  let count = amount =>
    if (amount >= 500) {
      5;
    } else if (amount >= 200) {
      4;
    } else if (amount >= 50) {
      3;
    } else if (amount >= 20) {
      2;
    } else {
      1;
    };

  [@react.component]
  let make = (~amount) =>
    <span className={"chip-stack " ++ tierClass(amount)} ariaHidden={true}>
      {Array.init(count(amount), chipIndex =>
         <svg className="poker-chip" key={string_of_int(chipIndex)} viewBox="0 0 40 40" ariaHidden={true}>
           <circle cx="20" cy="20" r="18" fill="currentColor" />
           <path
             fill="#f7f1df"
             d="M18 2h4v6h-4zM18 32h4v6h-4zM2 18h6v4H2zM32 18h6v4h-4zM6.2 8.8l2.8-2.8 4.3 4.3-2.8 2.8zM26.7 29.7l2.8-2.8 4.3 4.3-2.8 2.8zM6.2 31.2l4.3-4.3 2.8 2.8-4.3 4.3zM26.7 10.3l4.3-4.3 2.8 2.8-4.3 4.3z"
           />
           <circle cx="20" cy="20" r="11" fill="none" stroke="#f7f1df" strokeWidth="1.5" />
           <circle cx="20" cy="20" r="7.5" fill="currentColor" stroke="#f7f1df" strokeWidth="1" />
         </svg>
       )->React.array}
    </span>;
};

[@react.component]
let make = (~game: game, ~index: int) => {
  let player = game.players[index];
  let active = game.currentPlayer == Some(index);
  let showdown = game.handOver && game.street == Showdown;
  let reveal = index == PokerEngine.humanIndex || (showdown && !player.folded && !player.busted);
  let hasCards = Array.length(player.holeCards) > 0;
  let classes =
    "seat seat-"
    ++ string_of_int(index)
    ++ (active ? " seat-active" : "")
    ++ (player.folded ? " seat-folded" : "")
    ++ (player.busted ? " seat-busted" : "");
  let label =
    player.name
    ++ ", "
    ++ string_of_int(player.chips)
    ++ " chips"
    ++ (game.handNumber > 0 && game.dealer == index && !player.busted ? ", dealer" : "")
    ++ (game.handNumber > 0 && game.smallBlind == index && !player.busted ? ", small blind" : "")
    ++ (game.handNumber > 0 && game.bigBlind == index && !player.busted ? ", big blind" : "")
    ++ (active ? ", active turn" : "")
    ++ (player.busted ? ", busted" : "");

  <div className=classes role="group" ariaLabel=label>
    <div className="avatar" ariaHidden={true}>
      <span> {React.string(initials(player.name))} </span>
    </div>
    {game.handNumber > 0 && game.dealer == index && !player.busted
       ? <span className="dealer-button" title="Dealer" ariaLabel="Dealer"> {React.string("D")} </span>
       : React.null}
    {game.handNumber > 0 && game.smallBlind == index && !player.busted
       ? <span className="blind-badge"> {React.string("SB")} </span>
       : React.null}
    {game.handNumber > 0 && game.bigBlind == index && !player.busted
       ? <span className="blind-badge blind-badge-bb"> {React.string("BB")} </span>
       : React.null}
    <div className="seat-cards">
      {hasCards
         ? Array.init(Array.length(player.holeCards), cardIndex =>
             <PokerCard
               key={string_of_int(game.handNumber) ++ "-" ++ string_of_int(cardIndex)}
               card={Some(player.holeCards[cardIndex])}
               hidden={!reveal}
               compact=true
             />
           )
           ->React.array
         : React.null}
    </div>
    <div className="seat-panel">
      <strong> {React.string(player.name)} </strong>
      <span className="stack"> {React.string(string_of_int(player.chips) ++ " chips")} </span>
      {player.lastAction == ""
         ? React.null
         : <span
               className="last-action"
               key={string_of_int(game.handNumber) ++ PokerEngine.streetName(game.street) ++ player.lastAction}>
               {React.string(player.lastAction)}
             </span>}
    </div>
    {player.streetCommitted > 0 && !game.handOver
       ? <span
           className="seat-bet"
           role="img"
           ariaLabel={"Bet " ++ string_of_int(player.streetCommitted) ++ " chips"}>
           <ChipStack amount={player.streetCommitted} />
           <span className="seat-bet-amount" ariaHidden={true}>
             {React.string(string_of_int(player.streetCommitted))}
           </span>
         </span>
       : React.null}
  </div>;
};
