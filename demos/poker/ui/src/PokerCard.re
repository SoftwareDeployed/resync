open PokerTypes;

/* The table is rendered by both Dream and Melange. Only the browser measures
   the settled card positions, after React commits a new game snapshot. */
[@melange_only]
let useMotion = (game: game) =>
  React.useLayoutEffect1(() => {
    switch (ReactDOM.querySelector(".table-felt")) {
    | Some(table) => PokerCardMotion.animateTable(table, game.dealer)
    | None => ()
    };
    None;
  }, [|game|]);

[@native_only]
let useMotion = (_game: game) => ();

/* Original artwork, on a 180 x 252 poker-size card. The corner indices are
   paths so their weight and alignment don't depend on a device's fonts. */
let indexPath = rank =>
  switch (rank) {
  | 14 => "M1 40 13 1h2l12 39M6 28h16"
  | 13 => "M3 0v40M26 0 3 24M13 14l14 26"
  | 12 => "M14 2C0 2 0 37 14 37S28 2 14 2ZM14 25l13 16"
  | 11 => "M6 3h22M22 4v23C22 41 3 42 3 26"
  | 10 => "M-3 9 4 3v37M22 3c-11 0-11 34 0 34S33 3 22 3Z"
  | 9 => "M5 32c8 12 20 4 20-15C25-2 4-2 4 13c0 14 20 14 20-1"
  | 8 => "M14 2C2 2 1 15 14 19s15 19 0 19S1 23 14 19 26 2 14 2Z"
  | 7 => "M2 10V3h24C18 15 12 28 12 40"
  | 6 => "M23 8C15-4 3 4 3 23c0 19 21 19 21 4 0-14-20-14-20 1"
  | 5 => "M25 3H6L4 20c11-11 21-4 21 6 0 14-17 16-22 5"
  | 4 => "M20 40V1L2 28h27"
  | 3 => "M3 9C10-4 34 5 19 17l-7 3c18-2 15 24-3 17l-6-5"
  | _ => "M3 13C3-1 25-1 25 12 25 22 4 28 3 37h24"
  };

let suitPath = suit =>
  switch (suit) {
  | Hearts => "M0 19C-5 8-19 1-19-8-19-21-5-23 0-12 5-23 19-21 19-8 19 1 5 8 0 19Z"
  | Diamonds => "M0-21Q7-9 16 0 7 9 0 21-7 9-16 0-7-9 0-21Z"
  | Clubs => "M-3-3C-15-12-7-20 0-20S15-12 3-3C14-11 23 1 17 9 11 16 4 11 2 6Q2 14 8 19H-8Q-2 14-2 6C-4 11-11 16-17 9-23 1-14-11-3-3Z"
  | Spades => "M0-20C-4-12-19-5-19 4-19 15-7 17-2 7Q-3 15-9 20H9Q3 15 2 7C7 17 19 15 19 4 19-5 4-12 0-20Z"
  };

let corner = (card: card) =>
  <g>
    <path className="card-rank" d={indexPath(card.rank)} transform="translate(8 9)" />
    <path className="card-suit" d={suitPath(card.suit)} transform="translate(22 70) scale(.73)" />
  </g>;

/* The lower pips, like the second index and the courts, read from the
   opposite end. Center pips on odd-numbered cards stay upright. */
let pip = (suit, x, y) => {
  let position = "translate(" ++ string_of_int(x) ++ " " ++ string_of_int(y) ++ ")";
  <path className="pip" d={suitPath(suit)} transform={position ++ " scale(.85)" ++ (y > 126 ? " rotate(180)" : "")} />;
};

let spots = (card: card) => {
  let rank = card.rank;
  let row = y =>
    <g> {pip(card.suit, 66, y)} {pip(card.suit, 114, y)} </g>;
  <g>
    {rank <= 3 ? pip(card.suit, 90, 38) : row(38)}
    {rank <= 3 ? pip(card.suit, 90, 214) : row(214)}
    {switch (rank) {
     | 3 | 5 => pip(card.suit, 90, 126)
     | 6 => row(126)
     | 7 => <g> {row(126)} {pip(card.suit, 90, 82)} </g>
     | 8 => <g> {row(126)} {pip(card.suit, 90, 82)} {pip(card.suit, 90, 170)} </g>
     | 9 => <g> {row(97)} {row(155)} {pip(card.suit, 90, 126)} </g>
     | 10 => <g> {row(97)} {row(155)} {pip(card.suit, 90, 67)} {pip(card.suit, 90, 185)} </g>
     | _ => React.null
     }}
  </g>;
};

let ace = suit =>
  <g transform="translate(90 126)">
    <path className="pip" d={suitPath(suit)} transform="scale(2.35)" />
    {suit == Spades
       ? <g fill="#fffcf3">
           <path d="M0-31C-6-18-35-5-35 10c0 12 15 18 25 7C-23 23-32 17-30 7-27-3-8-12 0-31ZM0-31C6-18 35-5 35 10c0 12-15 18-25 7C23 23 32 17 30 7 27-3 8-12 0-31Z" />
           <path d="M0-15Q3-3 15 0 3 3 0 15-3 3-15 0-3-3 0-15Z" />
         </g>
       : React.null}
  </g>;

/* Two-way court engraving: a shared brocade coat and profile, with a
   different headdress, hair and regalia at each rank. */
let courtHalf = (card: card) => {
  let king = card.rank == 13;
  let queen = card.rank == 12;
  <g transform="translate(43 22)" className="court">
    <path fill="#fff9e9" d="M0 0H94V104H0Z" />
    <path fill="#254b90" d="M1 104V79L43 59 78 48 93 75v29Z" />
    <path fill="#d9293f" d="M1 104V80l19-9 32 33M93 104V64L77 55 41 104Z" />
    <path fill="#f6bf4e" d="M1 80l9-5 32 29H28Zm92 9V73L59 104h16Z" />
    <path stroke="#ffe9ae" fill="none" d="M4 98l5-7 6 7-5 5ZM77 72l-6-6M65 84l-6-6M53 96l-6-6" />
    <path fill="#f5bd49" d="M40 24C77-2 91 30 83 51c-2 4 5 11 8 11-7 11-28 12-38 1L36 39Z" />
    <path fill="#fff2d5" d="M41 24 33 41l-5 6 7 2c0 9 4 14 14 13l-2 9 17-1-6-21c9 0 11-12 3-12l-1-10Z" />
    <path fill="none" d="M40 36l9 1-4 3h-5m-3 13h7M70 32q11 6 3 18t8 12" />
    {king
       ? <g>
           <path fill="#eca92e" d="M34 52q4-6 13-4l12-9v19L45 75Q29 66 34 52Z" />
           <path fill="none" d="M35 54h10l7-5m-13 9 5 8 9-12" />
           <path fill="#f5be41" d="M36 30 28 5l17 10 8-12 10 12L83 5 72 31Z" />
           <path fill="#d9293f" d="M35 22h40l-3 8H37Z" />
           <path fill="#254b90" d="M48 24l6-7 7 7-7 8Z" />
         </g>
       : queen
           ? <g>
               <path fill="#d9293f" d="M32 30Q44-6 72 12L86 49 72 46Q62 23 32 30Z" />
               <path fill="#f7c649" d="M35 23 34 6l12 7L57 2l8 13L78 9l-5 16Q54 15 35 23Z" />
               <path fill="#f7c649" d="M63 48l5 7-5 7-5-7Z" />
               <path fill="#317056" d="M14 55v20l11-12-11 4-9-5 9 13" />
               <path fill="#d9293f" d="M14 42q9-6 8 3 10 7 0 11-5 8-9 1-10 4-7-5-5-8 4-7Z" />
               <circle cx="14" cy="51" r="4" fill="#f7c649" />
             </g>
           : <g>
               <path fill="#d9293f" d="M29 28Q28 8 59 6q31 1 23 21L67 38 55 28Z" />
               <path fill="#f5be41" d="M27 24Q47 17 68 25l-4 8q-18-9-37-1Z" />
               <path fill="#fff2d5" d="M65 27Q66 2 90 4 84 26 65 27Z" />
               <path fill="#152238" d="M35 49q14-5 18 4l-12-2-7 1Z" />
             </g>}
    <path fill="#f8ce62" d="M25 71 42 84l20-14 8 4-28 23-24-21Z" />
    <path fill="#fff5d2" d="M42 80l8 9-8 10-8-10Z" />
    <path d={suitPath(card.suit)} transform="translate(16 19) scale(.68)" stroke="none" />
  </g>;
};

let design = (card: card) =>
  if (card.rank == 14) {
    ace(card.suit);
  } else if (card.rank >= 11) {
    <g>
      {courtHalf(card)}
      <g transform="rotate(180 90 126)"> {courtHalf(card)} </g>
    </g>;
  } else {
    spots(card);
  };

let face = (card: card) =>
  <svg className="card-face" viewBox="0 0 180 252" fill="currentColor" ariaHidden={true}>
    {corner(card)}
    <g transform="rotate(180 90 126)"> {corner(card)} </g>
    {design(card)}
  </svg>;

module Back = {
  [@react.component]
  let make = (~pack=false) =>
    <span className="card-back" ariaHidden={true}>
      <svg viewBox="-60 -60 120 120" fill="none" stroke="#ffecbf" strokeWidth="3">
        <path d="M0-58 13-46 29-50 34-34 50-29 46-13 58 0 46 13 50 29 34 34 29 50 13 46 0 58-13 46-29 50-34 34-50 29-46 13-58 0-46-13-50-29-34-34-29-50-13-46Z" fill="#183968" />
        <circle r="39" strokeWidth="4" />
        <circle r="32" />
        /* The pack has a fixed spade seal. A moving card never carries a suit on its back. */
        {pack
           ? <path d={suitPath(Spades)} fill="#ffecbf" stroke="none" />
           : <g>
               <path d="M0-24 5-12 17-17 12-5 24 0 12 5 17 17 5 12 0 24-5 12-17 17-12 5-24 0-12-5-17-17-5-12Z" fill="#ffecbf" stroke="none" />
               <circle r="6" fill="#183968" stroke="none" />
             </g>}
      </svg>
    </span>;
};

module Piles = {
  /* The server redacts the deck and opponents' faces. Only the public card
     counts are needed. A fold moves two dealt cards, never replenishes stock. */
  [@react.component]
  let make = (~game: game) => {
    let (dealt, mucked) = PokerEngine.pileCounts(game);
    <>
      <div className="card-pack" role="img" ariaLabel={"Deck: " ++ string_of_int(52 - dealt) ++ " cards"}>
        /* Each spacer lowers the top sheet by one paper thickness. The motion
           hook holds it flat until that card actually leaves the pack. */
        {Array.init(dealt, i =>
           <span className="pack-step" key={string_of_int(i)} />
         )->React.array}
        <Back pack=true />
      </div>
      <div className="muck-pile" role="img" ariaLabel={"Muck: " ++ string_of_int(mucked) ++ " cards"}>
        {Array.init(mucked, i =>
           <span className="muck-card" key={string_of_int(i)}> <Back /> </span>
         )->React.array}
      </div>
    </>;
  };
};

[@react.component]
let make = (~card: option(card), ~hidden=false, ~compact=false) => {
  let classes = compact ? "playing-card playing-card-compact" : "playing-card";
  switch (card) {
  | None => <div className={classes ++ " card-placeholder"} ariaHidden={true} />
  | Some(card) =>
    let ink = switch (card.suit) {
    | Hearts | Diamonds => " card-red"
    | Spades | Clubs => " card-black"
    };
    <div
      className={classes ++ (hidden ? " card-hidden" : ink)}
      role="img"
      ariaLabel={hidden ? "Face-down card" : PokerHand.cardName(card)}>
      <div className="card-flip">
        <Back />
        {hidden ? React.null : face(card)}
      </div>
    </div>
  };
};
