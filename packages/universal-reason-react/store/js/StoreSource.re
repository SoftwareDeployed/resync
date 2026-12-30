type actions('a) = {
  get: unit => 'a,
  set: 'a => unit,
  update: ('a => 'a) => unit,
  revision: unit => int,
};

type t('a) = {
  value: 'a,
  get: unit => 'a,
  set: 'a => unit,
  update: ('a => 'a) => unit,
  revision: unit => int,
};

let make = (~afterSet=((_next: 'a) => ()), ~mount: option(actions('a) => unit)=?, initial: 'a) : t('a) => {
  let currentValue = ref(initial);
  let revisionValue = ref(0);
  let publish = ref((_next: 'a) => ());
  let set = next => {
    currentValue := next;
    incr(revisionValue);
    publish.contents(next);
    afterSet(next);
  };

  let actions = {
    get: () => currentValue.contents,
    set,
    update: reducer => set(reducer(currentValue.contents)),
    revision: () => revisionValue.contents,
  };

  let value =
    switch%platform () {
    | Melange =>
      Tilia.Core.source(. initial, (. _value, setValue) => {
        /* Tilia binds on first read, which may follow a snapshot or cache
           restore. Publish the latest value without repeating afterSet. */
        publish := setValue;
        if (revisionValue.contents > 0) {setValue(currentValue.contents)};
      })
    | Native => initial
    };

  (switch%platform () {
   | Melange =>
     switch (mount) {
     | Some(runMount) => runMount(actions)
     | None => ()
     };
   | Native => ()
   });

  {
    value,
    get: actions.get,
    set: actions.set,
    update: actions.update,
    revision: actions.revision,
  };
};
