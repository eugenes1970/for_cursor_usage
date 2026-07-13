#ifndef MH_CPP11_OACOLL_WRAPPER_H_
#define MH_CPP11_OACOLL_WRAPPER_H_

#include "oaDesignDB.h"
#include <memory>

BEGIN_OA_NAMESPACE
template <typename T> class oa_iterator;

template <typename T>
class oa_iterator<T*> : public std::iterator<std::input_iterator_tag, T> {
    std::shared_ptr<oaIter<T>> it;
    T* val;

public:
    oa_iterator() : val(nullptr) {}
    template<typename U>
    oa_iterator(const oaCollection<T, U>& coll) : it(std::make_shared<oaIter<T>>(coll)) { val = it->getNext(); }
    
    T* operator*() { return val; }
    
    oa_iterator& operator++() { 
        val = it->getNext(); 
        return *this; 
    }

    bool operator!=(const oa_iterator& second) const { return val != second.val; }
    bool operator==(const oa_iterator& second) const { return !(*this != second); }
    
    template<typename U>
    friend oa_iterator<T*> end(oaCollection<T, U>&);
};

template<typename T, typename U>
oa_iterator<T*> begin(oaCollection<T, U>&& coll) {
    return oa_iterator<T*>(coll);
}
template<typename T, typename U>
oa_iterator<T*> begin(const oaCollection<T, U>& coll) {
    return oa_iterator<T*>(coll);
}

template<typename T, typename U>
oa_iterator<T*> end(oaCollection<T, U>&& coll) {
    return oa_iterator<T*>();
}
template<typename T, typename U>
oa_iterator<T*> end(const oaCollection<T, U>& coll) {
    return oa_iterator<T*>();
}
END_OA_NAMESPACE

#endif
